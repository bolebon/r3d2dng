// r3d2dng - export any frame of a RED .R3D clip (including Nikon R3D NE) as a DNG still.
//
// Decoding is done by RED's own REDline tool (installed with REDCINE-X PRO). REDline is asked
// for the "primary development only" image: demosaiced, white balanced, REDWideGamutRGB,
// Log3G10, with no tone mapping, roll-off, sharpening or noise reduction. This program then
// undoes the Log3G10 curve and stores the scene-linear data as a 16-bit "Linear Raw" DNG with
// the colour metadata a raw converter needs.
//
// Build:  clang++ -std=c++17 -O2 -o r3d2dng r3d2dng.cpp

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
namespace fs = std::filesystem;

static const char* kVersion = "1.2";
static const char* kDefaultRedline =
    "/Applications/REDCINE-X Professional/REDCINE-X PRO.app/Contents/MacOS/REDline";

// ----------------------------------------------------------------------------------------------
// Small utilities
// ----------------------------------------------------------------------------------------------

[[noreturn]] static void die(const std::string& msg) {
    fprintf(stderr, "r3d2dng: %s\n", msg.c_str());
    exit(1);
}

static std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

static std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    size_t start = 0;
    for (;;) {
        size_t p = s.find(sep, start);
        if (p == std::string::npos) { out.push_back(s.substr(start)); break; }
        out.push_back(s.substr(start, p - start));
        start = p + 1;
    }
    return out;
}

// First number found in a string such as "F2.8", "28mm" or "59.94". Returns fallback if none.
static double firstNumber(const std::string& s, double fallback = 0) {
    size_t i = s.find_first_of("0123456789");
    if (i == std::string::npos) return fallback;
    if (i > 0 && s[i - 1] == '-') i--;
    return atof(s.c_str() + i);
}

static std::string digitsOnly(const std::string& s) {
    std::string d;
    for (char c : s) if (c >= '0' && c <= '9') d += c;
    return d;
}

static void parallelFor(int n, const std::function<void(int)>& fn) {
    int nt = std::max(1u, std::min<unsigned>(std::thread::hardware_concurrency(), (unsigned)n));
    std::atomic<int> next{0};
    std::vector<std::thread> pool;
    for (int t = 0; t < nt; t++)
        pool.emplace_back([&] { for (int i; (i = next++) < n;) fn(i); });
    for (auto& t : pool) t.join();
}

// Run a program (no shell), capturing stdout+stderr.
struct ProcResult { int status = -1; std::string out; };

static ProcResult runProcess(const std::vector<std::string>& args) {
    ProcResult r;
    int pfd[2];
    if (pipe(pfd) != 0) die("pipe() failed");
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, pfd[1], 1);
    posix_spawn_file_actions_adddup2(&fa, pfd[1], 2);
    posix_spawn_file_actions_addclose(&fa, pfd[0]);
    posix_spawn_file_actions_addclose(&fa, pfd[1]);
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    pid_t pid;
    int rc = posix_spawnp(&pid, argv[0], &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    close(pfd[1]);
    if (rc != 0) { close(pfd[0]); die("cannot run " + args[0] + ": " + strerror(rc)); }
    char buf[65536];
    for (;;) {
        ssize_t n = read(pfd[0], buf, sizeof buf);
        if (n > 0) r.out.append(buf, (size_t)n);
        else if (n == 0 || errno != EINTR) break;
    }
    close(pfd[0]);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    r.status = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    return r;
}

static std::string lastLines(const std::string& s, int n) {
    auto lines = split(s, '\n');
    while (!lines.empty() && trim(lines.back()).empty()) lines.pop_back();
    std::string out;
    for (size_t i = lines.size() > (size_t)n ? lines.size() - n : 0; i < lines.size(); i++)
        out += "    " + lines[i] + "\n";
    return out;
}

// Temp directory that is removed on exit / Ctrl-C.
static std::string gTempDir;
static void cleanupTemp() {
    if (!gTempDir.empty()) { std::error_code ec; fs::remove_all(gTempDir, ec); gTempDir.clear(); }
}
static void onSignal(int sig) { cleanupTemp(); _exit(128 + sig); }

// ----------------------------------------------------------------------------------------------
// 3x3 matrix helpers and colour science
// ----------------------------------------------------------------------------------------------

struct Mat3 { double m[3][3]; };

static Mat3 mul(const Mat3& a, const Mat3& b) {
    Mat3 r{};
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++)
        for (int k = 0; k < 3; k++) r.m[i][j] += a.m[i][k] * b.m[k][j];
    return r;
}

static Mat3 inverse(const Mat3& a) {
    const auto& m = a.m;
    double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1])
               - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
               + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    Mat3 r;
    r.m[0][0] =  (m[1][1] * m[2][2] - m[1][2] * m[2][1]) / det;
    r.m[0][1] = -(m[0][1] * m[2][2] - m[0][2] * m[2][1]) / det;
    r.m[0][2] =  (m[0][1] * m[1][2] - m[0][2] * m[1][1]) / det;
    r.m[1][0] = -(m[1][0] * m[2][2] - m[1][2] * m[2][0]) / det;
    r.m[1][1] =  (m[0][0] * m[2][2] - m[0][2] * m[2][0]) / det;
    r.m[1][2] = -(m[0][0] * m[1][2] - m[0][2] * m[1][0]) / det;
    r.m[2][0] =  (m[1][0] * m[2][1] - m[1][1] * m[2][0]) / det;
    r.m[2][1] = -(m[0][0] * m[2][1] - m[0][1] * m[2][0]) / det;
    r.m[2][2] =  (m[0][0] * m[1][1] - m[0][1] * m[1][0]) / det;
    return r;
}

// REDWideGamutRGB -> CIE XYZ (D65 white), from RED's "REDWideGamutRGB and Log3G10" white paper.
static const Mat3 kRwgToXyz = {{{ 0.735275,  0.068609,  0.146571},
                                { 0.286694,  0.842979, -0.129673},
                                {-0.079681, -0.347343,  1.516082}}};

static const Mat3 kXyzToSrgb = {{{ 3.2404542, -1.5371385, -0.4985314},
                                 {-0.9692660,  1.8760108,  0.0415560},
                                 { 0.0556434, -0.2040259,  1.0572252}}};

// Bradford chromatic adaptation from the RWG white (D65) to the DNG profile connection white (D50).
static Mat3 bradfordD65toD50() {
    const Mat3 ma = {{{ 0.8951,  0.2664, -0.1614},
                      {-0.7502,  1.7135,  0.0367},
                      { 0.0389, -0.0685,  1.0296}}};
    double ws[3], wd[3] = {0.9642, 1.0, 0.8249};
    for (int i = 0; i < 3; i++) ws[i] = kRwgToXyz.m[i][0] + kRwgToXyz.m[i][1] + kRwgToXyz.m[i][2];
    Mat3 scale{};
    for (int i = 0; i < 3; i++) {
        double cs = 0, cd = 0;
        for (int k = 0; k < 3; k++) { cs += ma.m[i][k] * ws[k]; cd += ma.m[i][k] * wd[k]; }
        scale.m[i][i] = cd / cs;
    }
    return mul(inverse(ma), mul(scale, ma));
}

// Log3G10 code value (0..1) -> scene-linear (18% grey = 0.18). RED's published inverse.
static double log3g10ToLinear(double x) {
    const double a = 0.224282, b = 155.975327, c = 0.01, g = 15.1927;
    if (x < 0.0) return x / g - c;
    return (pow(10.0, x / a) - 1.0) / b - c;
}

// ----------------------------------------------------------------------------------------------
// Clip metadata (via REDline --printMeta)
// ----------------------------------------------------------------------------------------------

struct FrameMeta { std::string tc; double aperture = 0, focalLength = 0, focusDistance = 0; };

struct Clip {
    std::string path, redline;
    std::map<std::string, std::string> meta;
    std::vector<FrameMeta> frames;   // may be empty if per-frame metadata is unavailable
    int width = 0, height = 0, totalFrames = 0;
    double fps = 0;

    std::string get(const std::string& k) const {
        auto it = meta.find(k);
        return it == meta.end() ? "" : it->second;
    }
};

static Clip loadClip(const std::string& redline, const std::string& path, bool perFrame = true) {
    Clip c;
    c.path = path;
    c.redline = redline;

    ProcResult r = runProcess({redline, "--i", path, "--printMeta", "1", "--silent"});
    for (auto& line : split(r.out, '\n')) {
        size_t p = line.rfind(":\t");
        if (p == std::string::npos) continue;
        std::string key = trim(line.substr(0, p));
        while (!key.empty() && key.back() == ':') key.pop_back();
        std::string val = trim(line.substr(p + 2));
        if (!val.empty() && c.meta.find(key) == c.meta.end()) c.meta[key] = val;
    }
    c.width = atoi(c.get("Frame Width").c_str());
    c.height = atoi(c.get("Frame Height").c_str());
    c.totalFrames = atoi(c.get("Total Frames").c_str());
    c.fps = atof(c.get("FPS").c_str());
    if (c.width <= 0 || c.height <= 0 || c.totalFrames <= 0)
        die("REDline could not read this clip:\n" + lastLines(r.out, 8));

    if (!perFrame) return c;

    // Per-frame table: FrameNo,Timecode,Timestamp,Aperture,Focus Distance,Focal Length,...
    r = runProcess({redline, "--i", path, "--printMeta", "5", "--silent"});
    int iNo = -1, iTc = -1, iAp = -1, iFd = -1, iFl = -1;
    for (auto& rawLine : split(r.out, '\n')) {
        std::string line = trim(rawLine);
        if (line.empty()) continue;
        auto f = split(line, ',');
        if (iNo < 0) {
            for (size_t i = 0; i < f.size(); i++) {
                std::string h = trim(f[i]);
                if (h == "FrameNo") iNo = (int)i;
                else if (h == "Timecode") iTc = (int)i;
                else if (h == "Aperture") iAp = (int)i;
                else if (h == "Focus Distance") iFd = (int)i;
                else if (h == "Focal Length") iFl = (int)i;
            }
            continue;
        }
        if ((int)f.size() <= iNo || atoi(f[iNo].c_str()) != (int)c.frames.size()) continue;
        FrameMeta fm;
        auto col = [&](int i) { return i >= 0 && i < (int)f.size() ? trim(f[i]) : std::string(); };
        fm.tc = col(iTc);
        fm.aperture = firstNumber(col(iAp));
        fm.focusDistance = firstNumber(col(iFd));
        fm.focalLength = firstNumber(col(iFl));
        c.frames.push_back(fm);
    }
    if ((int)c.frames.size() != c.totalFrames) c.frames.clear();
    return c;
}

static std::string squeezeLabel(double f);

static void printInfo(const Clip& c) {
    auto row = [](const char* k, const std::string& v) { if (!v.empty()) printf("  %-14s %s\n", k, v.c_str()); };
    printf("%s\n", c.path.c_str());
    row("Camera", c.get("Camera Model"));
    row("Firmware", c.get("Firmware Version"));
    row("Codec", c.get("REDCODE"));
    row("Resolution", std::to_string(c.width) + " x " + std::to_string(c.height));
    char buf[128];
    snprintf(buf, sizeof buf, "%.3f", c.fps);
    row("Frame rate", buf);
    snprintf(buf, sizeof buf, "%d  (numbered 0 to %d)", c.totalFrames, c.totalFrames - 1);
    row("Frames", buf);
    if (!c.frames.empty()) row("Timecode", c.frames.front().tc + "  to  " + c.frames.back().tc);
    row("Time of day TC", c.get("Abs TC"));
    row("ISO", c.get("ISO"));
    if (!c.get("Kelvin").empty()) row("White balance", c.get("Kelvin") + " K, tint " + c.get("Tint"));
    if (!c.get("Shutter (1/sec)").empty()) row("Shutter", "1/" + c.get("Shutter (1/sec)") + " s");
    row("Aperture", c.get("Aperture"));
    row("Focal length", c.get("Focal Length"));
    row("Lens", c.get("Lens Name"));
    if (atof(c.get("Pixel Aspect Ratio").c_str()) > 1.0) row("Anamorphic", squeezeLabel(atof(c.get("Pixel Aspect Ratio").c_str())) + " squeeze");
    row("Recorded", c.get("Date") + " " + c.get("Timestamp"));
}

// ----------------------------------------------------------------------------------------------
// TIFF reader (just enough for REDline's 16-bit RGB output)
// ----------------------------------------------------------------------------------------------

struct Image16 { int w = 0, h = 0; std::vector<uint16_t> px; };   // interleaved RGB

static Image16 readTiff16(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) die("cannot open decoded frame " + path);
    fseeko(f, 0, SEEK_END);
    off_t fileSize = ftello(f);
    uint8_t hdr[8];
    fseeko(f, 0, SEEK_SET);
    if (fread(hdr, 1, 8, f) != 8) die("decoded frame is truncated");
    bool le = hdr[0] == 'I' && hdr[1] == 'I';
    bool be = hdr[0] == 'M' && hdr[1] == 'M';
    if (!le && !be) die("decoded frame is not a TIFF file");
    auto u16 = [&](const uint8_t* p) { return le ? (uint32_t)(p[0] | p[1] << 8) : (uint32_t)(p[1] | p[0] << 8); };
    auto u32 = [&](const uint8_t* p) {
        return le ? (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24
                  : (uint32_t)p[3] | (uint32_t)p[2] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[0] << 24;
    };
    if (u16(hdr + 2) != 42) die("decoded frame is not a classic TIFF file");

    uint8_t nb[2];
    fseeko(f, u32(hdr + 4), SEEK_SET);
    if (fread(nb, 1, 2, f) != 2) die("decoded frame is truncated");
    int n = (int)u16(nb);
    std::vector<uint8_t> dir((size_t)n * 12);
    if (fread(dir.data(), 1, dir.size(), f) != dir.size()) die("decoded frame is truncated");

    // Read an array-valued tag (SHORT or LONG).
    auto values = [&](const uint8_t* e) {
        uint32_t type = u16(e + 2), count = u32(e + 4);
        size_t sz = type == 3 ? 2 : type == 4 ? 4 : 0;
        std::vector<uint32_t> v;
        if (!sz) return v;
        std::vector<uint8_t> data(sz * count);
        if (data.size() <= 4) memcpy(data.data(), e + 8, data.size());
        else {
            fseeko(f, u32(e + 8), SEEK_SET);
            if (fread(data.data(), 1, data.size(), f) != data.size()) die("decoded frame is truncated");
        }
        for (uint32_t i = 0; i < count; i++) v.push_back(sz == 2 ? u16(&data[i * 2]) : u32(&data[i * 4]));
        return v;
    };

    Image16 img;
    uint32_t compression = 1, spp = 1, planar = 1, photometric = 2;
    std::vector<uint32_t> bits, offsets, counts;
    for (int i = 0; i < n; i++) {
        const uint8_t* e = &dir[(size_t)i * 12];
        auto v = values(e);
        if (v.empty()) continue;
        switch (u16(e)) {
            case 256: img.w = (int)v[0]; break;
            case 257: img.h = (int)v[0]; break;
            case 258: bits = v; break;
            case 259: compression = v[0]; break;
            case 262: photometric = v[0]; break;
            case 273: offsets = v; break;
            case 277: spp = v[0]; break;
            case 279: counts = v; break;
            case 284: planar = v[0]; break;
        }
    }
    if (compression != 1 || spp != 3 || planar != 1 || photometric != 2 || bits.empty() || bits[0] != 16)
        die("decoded frame is not an uncompressed 16-bit RGB TIFF (unexpected REDline output)");
    if (img.w <= 0 || img.h <= 0 || offsets.empty() || offsets.size() != counts.size())
        die("decoded frame has an invalid TIFF layout");

    size_t total = (size_t)img.w * img.h * 3 * 2, got = 0;
    img.px.resize(total / 2);
    uint8_t* dst = reinterpret_cast<uint8_t*>(img.px.data());
    for (size_t s = 0; s < offsets.size() && got < total; s++) {
        size_t want = std::min<size_t>(counts[s], total - got);
        if ((off_t)offsets[s] + (off_t)want > fileSize) die("decoded frame is truncated");
        fseeko(f, offsets[s], SEEK_SET);
        if (fread(dst + got, 1, want, f) != want) die("decoded frame is truncated");
        got += want;
    }
    fclose(f);
    if (got != total) die("decoded frame is truncated");

    const uint16_t probe = 1;
    bool hostLE = *reinterpret_cast<const uint8_t*>(&probe) == 1;
    if (hostLE != le)
        for (auto& v : img.px) v = (uint16_t)(v << 8 | v >> 8);
    return img;
}

// ----------------------------------------------------------------------------------------------
// Lossless JPEG (ITU T.81 process 14, predictor 1) - the compression DNG uses for raw data
// ----------------------------------------------------------------------------------------------

struct HuffTable {
    uint8_t bits[17] = {0};      // bits[l] = number of codes of length l
    uint8_t vals[18] = {0};
    int nvals = 0;
    uint16_t code[17] = {0};
    uint8_t len[17] = {0};
};

// Optimal length-limited Huffman table (same procedure as libjpeg / T.81 Annex K.2).
static void buildHuffTable(const uint32_t freqIn[17], HuffTable& t) {
    long freq[257] = {0};
    int codesize[257] = {0}, others[257];
    for (int i = 0; i < 257; i++) others[i] = -1;
    for (int i = 0; i < 17; i++) freq[i] = freqIn[i];
    freq[256] = 1;   // reserved code point so no symbol gets the all-ones code
    for (;;) {
        int c1 = -1, c2 = -1;
        long v = LONG_MAX;
        for (int i = 0; i <= 256; i++) if (freq[i] && freq[i] <= v) { v = freq[i]; c1 = i; }
        v = LONG_MAX;
        for (int i = 0; i <= 256; i++) if (freq[i] && freq[i] <= v && i != c1) { v = freq[i]; c2 = i; }
        if (c2 < 0) break;
        freq[c1] += freq[c2];
        freq[c2] = 0;
        codesize[c1]++;
        while (others[c1] >= 0) { c1 = others[c1]; codesize[c1]++; }
        others[c1] = c2;
        codesize[c2]++;
        while (others[c2] >= 0) { c2 = others[c2]; codesize[c2]++; }
    }
    int bits[33] = {0};
    for (int i = 0; i <= 256; i++) if (codesize[i]) bits[codesize[i]]++;
    for (int i = 32; i > 16; i--) {
        while (bits[i] > 0) {
            int j = i - 2;
            while (bits[j] == 0) j--;
            bits[i] -= 2; bits[i - 1]++; bits[j + 1] += 2; bits[j]--;
        }
    }
    int i = 16;
    while (bits[i] == 0) i--;
    bits[i]--;   // drop the reserved code point
    for (int l = 1; l <= 16; l++) t.bits[l] = (uint8_t)bits[l];
    t.nvals = 0;
    for (int l = 1; l <= 32; l++)
        for (int s = 0; s < 17; s++) if (codesize[s] == l) t.vals[t.nvals++] = (uint8_t)s;
    uint32_t code = 0;
    int k = 0;
    for (int l = 1; l <= 16; l++) {
        for (int c = 0; c < t.bits[l]; c++) { int s = t.vals[k++]; t.code[s] = (uint16_t)code++; t.len[s] = (uint8_t)l; }
        code <<= 1;
    }
}

struct BitWriter {
    std::vector<uint8_t>& out;
    uint64_t acc = 0;
    int nbits = 0;
    explicit BitWriter(std::vector<uint8_t>& o) : out(o) {}
    inline void put(uint32_t value, int len) {
        acc = (acc << len) | value;
        nbits += len;
        while (nbits >= 8) {
            uint8_t b = (uint8_t)(acc >> (nbits - 8));
            out.push_back(b);
            if (b == 0xFF) out.push_back(0);
            nbits -= 8;
        }
    }
    void flush() { if (nbits > 0) put((1u << (8 - nbits)) - 1, 8 - nbits); }
};

// Encode one tw x th tile whose top-left corner is (x0, y0). Pixels beyond the image edge are
// filled by repeating the last row/column, as tiles must be stored at full size.
static std::vector<uint8_t> encodeLosslessJpegTile(const uint16_t* img, int W, int H,
                                                   int x0, int y0, int tw, int th) {
    const int NC = 3;
    std::vector<int16_t> diffs((size_t)tw * th * NC);
    std::vector<uint16_t> prevRow((size_t)tw * NC), row((size_t)tw * NC);
    uint32_t freq[NC][17] = {};

    auto ssssOf = [](int d) -> int {
        if (d == 0) return 0;
        if (d == -32768) return 16;
        int a = d < 0 ? -d : d;
        return 32 - __builtin_clz((unsigned)a);
    };

    for (int y = 0; y < th; y++) {
        const uint16_t* src = img + (size_t)std::min(y0 + y, H - 1) * W * NC;
        for (int x = 0; x < tw; x++) {
            const uint16_t* p = src + (size_t)std::min(x0 + x, W - 1) * NC;
            row[(size_t)x * NC] = p[0]; row[(size_t)x * NC + 1] = p[1]; row[(size_t)x * NC + 2] = p[2];
        }
        int16_t* d = &diffs[(size_t)y * tw * NC];
        for (int x = 0; x < tw; x++) {
            for (int c = 0; c < NC; c++) {
                uint16_t pred = x > 0 ? row[(size_t)(x - 1) * NC + c] : y > 0 ? prevRow[c] : (uint16_t)32768;
                int16_t diff = (int16_t)(uint16_t)(row[(size_t)x * NC + c] - pred);
                d[(size_t)x * NC + c] = diff;
                freq[c][ssssOf(diff)]++;
            }
        }
        std::swap(row, prevRow);
    }

    HuffTable ht[NC];
    for (int c = 0; c < NC; c++) buildHuffTable(freq[c], ht[c]);

    std::vector<uint8_t> out;
    out.reserve((size_t)tw * th * NC * 3 / 2);
    auto be16 = [&](int v) { out.push_back((uint8_t)(v >> 8)); out.push_back((uint8_t)v); };
    out.push_back(0xFF); out.push_back(0xD8);                         // SOI
    out.push_back(0xFF); out.push_back(0xC3);                         // SOF3 (lossless, Huffman)
    be16(8 + 3 * NC); out.push_back(16); be16(th); be16(tw); out.push_back(NC);
    for (int c = 0; c < NC; c++) { out.push_back((uint8_t)c); out.push_back(0x11); out.push_back(0); }
    for (int c = 0; c < NC; c++) {                                    // DHT
        out.push_back(0xFF); out.push_back(0xC4);
        be16(2 + 1 + 16 + ht[c].nvals);
        out.push_back((uint8_t)c);
        for (int l = 1; l <= 16; l++) out.push_back(ht[c].bits[l]);
        for (int i = 0; i < ht[c].nvals; i++) out.push_back(ht[c].vals[i]);
    }
    out.push_back(0xFF); out.push_back(0xDA);                         // SOS
    be16(6 + 2 * NC); out.push_back(NC);
    for (int c = 0; c < NC; c++) { out.push_back((uint8_t)c); out.push_back((uint8_t)(c << 4)); }
    out.push_back(1);   // predictor 1 (left neighbour)
    out.push_back(0); out.push_back(0);

    BitWriter bw(out);
    size_t n = diffs.size();
    for (size_t i = 0; i < n; i++) {
        int c = (int)(i % NC);
        int d = diffs[i];
        int s = ssssOf(d);
        bw.put(ht[c].code[s], ht[c].len[s]);
        if (s > 0 && s < 16) bw.put((uint32_t)(d < 0 ? d - 1 : d) & ((1u << s) - 1), s);
    }
    bw.flush();
    out.push_back(0xFF); out.push_back(0xD9);                         // EOI
    return out;
}

// ----------------------------------------------------------------------------------------------
// TIFF / DNG writer
// ----------------------------------------------------------------------------------------------

enum { T_BYTE = 1, T_ASCII = 2, T_SHORT = 3, T_LONG = 4, T_RATIONAL = 5, T_UNDEFINED = 7, T_SRATIONAL = 10 };

struct Ifd {
    struct Entry { uint16_t tag, type; uint32_t count; std::vector<uint8_t> data; };
    std::vector<Entry> entries;

    static void p16(std::vector<uint8_t>& b, uint32_t v) { b.push_back((uint8_t)v); b.push_back((uint8_t)(v >> 8)); }
    static void p32(std::vector<uint8_t>& b, uint32_t v) { p16(b, v & 0xFFFF); p16(b, v >> 16); }

    void bytes(uint16_t tag, uint16_t type, const std::vector<uint8_t>& v) { entries.push_back({tag, type, (uint32_t)v.size(), v}); }
    void ascii(uint16_t tag, const std::string& s) {
        std::vector<uint8_t> d(s.begin(), s.end());
        d.push_back(0);
        entries.push_back({tag, T_ASCII, (uint32_t)d.size(), d});
    }
    void shorts(uint16_t tag, const std::vector<uint32_t>& v) {
        std::vector<uint8_t> d;
        for (auto x : v) p16(d, x);
        entries.push_back({tag, T_SHORT, (uint32_t)v.size(), d});
    }
    void longs(uint16_t tag, const std::vector<uint32_t>& v) {
        std::vector<uint8_t> d;
        for (auto x : v) p32(d, x);
        entries.push_back({tag, T_LONG, (uint32_t)v.size(), d});
    }
    void rationals(uint16_t tag, const std::vector<double>& v, uint32_t den = 1000000) {
        std::vector<uint8_t> d;
        for (auto x : v) { p32(d, (uint32_t)llround(std::max(0.0, x) * den)); p32(d, den); }
        entries.push_back({tag, T_RATIONAL, (uint32_t)v.size(), d});
    }
    void rational(uint16_t tag, uint32_t num, uint32_t den) {
        std::vector<uint8_t> d;
        p32(d, num); p32(d, den);
        entries.push_back({tag, T_RATIONAL, 1, d});
    }
    void srationals(uint16_t tag, const std::vector<double>& v, int32_t den = 1000000) {
        std::vector<uint8_t> d;
        for (auto x : v) { p32(d, (uint32_t)(int32_t)llround(x * den)); p32(d, (uint32_t)den); }
        entries.push_back({tag, T_SRATIONAL, (uint32_t)v.size(), d});
    }

    size_t size() const {
        size_t s = 2 + 12 * entries.size() + 4;
        for (auto& e : entries) if (e.data.size() > 4) s += (e.data.size() + 1) & ~(size_t)1;
        return s;
    }

    // Serialise at absolute file offset `base`.
    std::vector<uint8_t> serialize(uint32_t base) const {
        std::vector<Entry> sorted = entries;
        std::stable_sort(sorted.begin(), sorted.end(), [](const Entry& a, const Entry& b) { return a.tag < b.tag; });
        std::vector<uint8_t> dir, extra;
        uint32_t extraBase = base + 2 + 12 * (uint32_t)sorted.size() + 4;
        p16(dir, (uint32_t)sorted.size());
        for (auto& e : sorted) {
            p16(dir, e.tag); p16(dir, e.type); p32(dir, e.count);
            if (e.data.size() <= 4) {
                for (size_t i = 0; i < 4; i++) dir.push_back(i < e.data.size() ? e.data[i] : 0);
            } else {
                p32(dir, extraBase + (uint32_t)extra.size());
                extra.insert(extra.end(), e.data.begin(), e.data.end());
                if (extra.size() & 1) extra.push_back(0);
            }
        }
        p32(dir, 0);   // no next IFD
        dir.insert(dir.end(), extra.begin(), extra.end());
        return dir;
    }
};

// ----------------------------------------------------------------------------------------------
// Frame export
// ----------------------------------------------------------------------------------------------

struct Options {
    std::string input, output, redline, preview;
    int previewRes = 4;          // REDline --res value used for previews: 2 = half, 4 = quarter, 8 = eighth
    bool json = false;
    std::vector<int> frames;
    std::vector<std::string> timecodes;
    bool info = false, force = false, uncompressed = false, quiet = false, chromaNR = false;
    int iso = 0, kelvin = 0;
    double tint = 0;
    bool hasTint = false;
    std::string desqueezeArg;    // as given on the command line: a factor, "auto" or "none"
    double desqueeze = 1.0;      // horizontal stretch for anamorphic footage; 1 = none
    bool desqueezeTagOnly = false;   // leave the pixels as shot and only record the stretch in the DNG
};

static bool isNumber(const std::string& s) {
    if (s.empty()) return false;
    char* end = nullptr;
    strtod(s.c_str(), &end);
    return end && *end == 0;
}

// res: REDline decode resolution, 1 = full (best debayer), 2 = half, 4 = quarter, 8 = eighth.
static std::string decodeFrame(const Clip& clip, const Options& opt, int frame, const std::string& tmpDir, int res = 1) {
    for (auto& e : fs::directory_iterator(tmpDir)) fs::remove_all(e.path());
    std::vector<std::string> args = {
        clip.redline, "--i", clip.path, "--outDir", tmpDir, "--o", "frame",
        "--format", "1",                       // TIFF (16-bit)
        "--start", std::to_string(frame), "--end", std::to_string(frame),
        "--res", std::to_string(res),
        "--primaryDev",                        // primary development only: ungraded RWG / Log3G10
        "--colorSciVersion", "3",              // IPP2
        "--colorSpace", "25",                  // REDWideGamutRGB
        "--gammaCurve", "34",                  // Log3G10
        "--outputToneMap", "3", "--rollOff", "0",
        "--NR", "0", "--OLPF", "0", "--flashingPixels", "0",
    };
    // REDline applies chroma noise reduction unless it is explicitly switched off.
    if (!opt.chromaNR) { args.push_back("--cnr"); args.push_back("0"); args.push_back("--deb"); args.push_back("0"); }

    // ISO and white balance are always passed explicitly: the clip's as-shot values unless
    // overridden. (REDline's own --useMeta gives the same pixels but ignores --res.)
    char tintBuf[32];
    snprintf(tintBuf, sizeof tintBuf, "%g", opt.tint);
    std::string iso = opt.iso > 0 ? std::to_string(opt.iso) : clip.get("ISO");
    std::string kelvin = opt.kelvin > 0 ? std::to_string(opt.kelvin) : clip.get("Kelvin");
    std::string tint = opt.hasTint ? tintBuf : clip.get("Tint");
    if (tint.empty()) tint = "0";
    if (isNumber(iso) && isNumber(kelvin) && isNumber(tint)) {
        args.insert(args.end(), {"--iso", iso, "--kelvin", kelvin, "--tint", tint});
    } else {
        // No usable as-shot values in the metadata: let REDline apply the clip's own.
        args.insert(args.end(), {"--useMeta", "--metaIgnoreFrameGuide"});
        if (opt.iso > 0) args.insert(args.end(), {"--iso", iso});
        if (opt.kelvin > 0) args.insert(args.end(), {"--kelvin", kelvin});
        if (opt.hasTint) args.insert(args.end(), {"--tint", tint});
    }

    ProcResult r = runProcess(args);
    for (auto& e : fs::directory_iterator(tmpDir)) {
        std::string ext = e.path().extension().string();
        if (ext == ".tif" || ext == ".tiff") return e.path().string();
    }
    die("REDline did not produce frame " + std::to_string(frame) + ". Its last output was:\n" + lastLines(r.out, 12));
}

// Display rendering used for the DNG's embedded preview and for --preview: average `block` x
// `block` pixels, convert REDWideGamutRGB to sRGB, apply a filmic tone curve (mid grey stays mid
// grey, highlights roll off instead of clipping) and the sRGB transfer curve.
struct Image8 { int w = 0, h = 0; std::vector<uint8_t> px; };

static Image8 renderDisplay(const Image16& src, int block, const std::vector<double>& lin) {
    Image8 out;
    out.w = src.w / block;
    out.h = src.h / block;
    out.px.resize((size_t)out.w * out.h * 3);
    const Mat3 toSrgb = mul(kXyzToSrgb, kRwgToXyz);
    std::vector<uint8_t> encode(4097);   // tone-mapped linear 0..1 -> 8-bit sRGB
    for (int i = 0; i <= 4096; i++) {
        double v = i / 4096.0;
        v = v <= 0.0031308 ? 12.92 * v : 1.055 * pow(v, 1 / 2.4) - 0.055;
        encode[i] = (uint8_t)std::lround(std::min(1.0, v) * 255.0);
    }
    parallelFor(out.h, [&](int ty) {
        for (int tx = 0; tx < out.w; tx++) {
            double acc[3] = {0, 0, 0};
            for (int y = 0; y < block; y++) {
                const uint16_t* p = &src.px[((size_t)(ty * block + y) * src.w + (size_t)tx * block) * 3];
                for (int x = 0; x < block; x++, p += 3) { acc[0] += lin[p[0]]; acc[1] += lin[p[1]]; acc[2] += lin[p[2]]; }
            }
            for (int c = 0; c < 3; c++) {
                double v = (toSrgb.m[c][0] * acc[0] + toSrgb.m[c][1] * acc[1] + toSrgb.m[c][2] * acc[2]) / (block * block);
                v = std::max(0.0, v) * 0.8;
                v = v * (2.51 * v + 0.03) / (v * (2.43 * v + 0.59) + 0.14);   // filmic curve (ACES fit)
                out.px[((size_t)ty * out.w + tx) * 3 + c] = encode[(int)std::lround(std::min(1.0, v) * 4096.0)];
            }
        }
    });
    return out;
}

// Anamorphic desqueeze of the raw data: stretch each row horizontally by `factor` with a
// Catmull-Rom cubic. The data is scene-linear, so this interpolates light, not code values.
static std::vector<uint16_t> stretchRawX(const std::vector<uint16_t>& src, int W, int H, double factor, int& outW) {
    outW = (int)std::lround(W * factor);
    std::vector<uint16_t> out((size_t)outW * H * 3);
    struct Tap { int i[4]; float w[4]; };
    std::vector<Tap> taps(outW);
    for (int x = 0; x < outW; x++) {
        double pos = (x + 0.5) / factor - 0.5;
        int base = (int)std::floor(pos);
        double t = pos - base, t2 = t * t, t3 = t2 * t;
        const double w[4] = {-0.5 * t3 + t2 - 0.5 * t, 1.5 * t3 - 2.5 * t2 + 1.0, -1.5 * t3 + 2.0 * t2 + 0.5 * t, 0.5 * t3 - 0.5 * t2};
        for (int k = 0; k < 4; k++) {
            taps[x].i[k] = std::min(std::max(base - 1 + k, 0), W - 1) * 3;
            taps[x].w[k] = (float)w[k];
        }
    }
    parallelFor(H, [&](int y) {
        const uint16_t* in = &src[(size_t)y * W * 3];
        uint16_t* o = &out[(size_t)y * outW * 3];
        for (int x = 0; x < outW; x++, o += 3) {
            const Tap& tp = taps[x];
            for (int c = 0; c < 3; c++) {
                float v = in[tp.i[0] + c] * tp.w[0] + in[tp.i[1] + c] * tp.w[1] + in[tp.i[2] + c] * tp.w[2] + in[tp.i[3] + c] * tp.w[3];
                o[c] = (uint16_t)std::lround(std::min(65535.0f, std::max(0.0f, v)));
            }
        }
    });
    return out;
}

// The same for display images (previews), where linear interpolation is enough.
static Image8 stretchX(const Image8& src, double factor) {
    if (factor <= 1.0 || src.w < 2) return src;
    Image8 out;
    out.w = (int)std::lround(src.w * factor);
    out.h = src.h;
    out.px.resize((size_t)out.w * out.h * 3);
    std::vector<int> left(out.w);
    std::vector<int> weight(out.w);   // weight of the right-hand neighbour, 0..256
    for (int x = 0; x < out.w; x++) {
        double pos = std::min(std::max((x + 0.5) / factor - 0.5, 0.0), src.w - 1.0);
        left[x] = std::min((int)pos, src.w - 2);
        weight[x] = (int)std::lround((pos - left[x]) * 256.0);
    }
    parallelFor(out.h, [&](int y) {
        const uint8_t* in = &src.px[(size_t)y * src.w * 3];
        uint8_t* o = &out.px[(size_t)y * out.w * 3];
        for (int x = 0; x < out.w; x++, o += 3) {
            const uint8_t* a = in + (size_t)left[x] * 3;
            for (int c = 0; c < 3; c++) o[c] = (uint8_t)((a[c] * (256 - weight[x]) + a[c + 3] * weight[x] + 128) >> 8);
        }
    });
    return out;
}

// "2", "2x", "1.33", "none" ... -> factor; 0 if it is not a usable squeeze factor.
static double parseSqueeze(std::string s) {
    for (auto& ch : s) ch = (char)tolower((unsigned char)ch);
    if (s == "none" || s == "off") return 1.0;
    if (!s.empty() && s.back() == 'x') s.pop_back();
    if (!isNumber(s)) return 0;
    double f = atof(s.c_str());
    return f >= 1.0 && f <= 4.0 ? f : 0;
}

static std::string squeezeLabel(double f) {
    char b[32];
    snprintf(b, sizeof b, "%gx", f);
    return b;
}

static std::vector<double> log3g10Table() {
    std::vector<double> lin(65536);
    for (int i = 0; i < 65536; i++) lin[i] = std::max(0.0, log3g10ToLinear(i / 65535.0));
    return lin;
}

// Date "YYYYMMDD" + time "HHMMSS" + seconds offset -> "YYYY:MM:DD HH:MM:SS" and sub-second digits.
static bool frameDateTime(const Clip& clip, int frame, std::string& dateTime, std::string& subSec) {
    std::string d = digitsOnly(clip.get("Date")), t = digitsOnly(clip.get("Timestamp"));
    if (d.size() != 8 || t.size() != 6) return false;
    struct tm tm = {};
    tm.tm_year = atoi(d.substr(0, 4).c_str()) - 1900;
    tm.tm_mon = atoi(d.substr(4, 2).c_str()) - 1;
    tm.tm_mday = atoi(d.substr(6, 2).c_str());
    tm.tm_hour = atoi(t.substr(0, 2).c_str());
    tm.tm_min = atoi(t.substr(2, 2).c_str());
    tm.tm_sec = atoi(t.substr(4, 2).c_str());
    double offset = clip.fps > 0 ? frame / clip.fps : 0;
    time_t base = timegm(&tm) + (time_t)floor(offset);
    struct tm out;
    gmtime_r(&base, &out);
    char buf[32];
    strftime(buf, sizeof buf, "%Y:%m:%d %H:%M:%S", &out);
    dateTime = buf;
    snprintf(buf, sizeof buf, "%03d", (int)((offset - floor(offset)) * 1000));
    subSec = buf;
    return true;
}

struct ExportStats { double whiteLinear = 0; size_t bytes = 0; int width = 0, height = 0; };

static ExportStats writeDng(const Clip& clip, const Options& opt, int frame, const Image16& src, const std::string& outPath) {
    const int W = src.w, H = src.h;
    const size_t nSamples = (size_t)W * H * 3;

    // --- Log3G10 -> linear. The brightest value in the frame becomes the DNG white level, so the
    //     full 16-bit range is used; BaselineExposure records the scale so brightness is unchanged.
    std::vector<double> lin = log3g10Table();

    int nChunks = 64;
    std::vector<uint16_t> chunkMax(nChunks, 0);
    parallelFor(nChunks, [&](int c) {
        size_t a = nSamples * c / nChunks, b = nSamples * (c + 1) / nChunks;
        uint16_t m = 0;
        for (size_t i = a; i < b; i++) m = std::max(m, src.px[i]);
        chunkMax[c] = m;
    });
    uint16_t maxCode = *std::max_element(chunkMax.begin(), chunkMax.end());
    double white = std::max(lin[maxCode], 1.0 / 64.0);

    std::vector<uint16_t> lut(65536);
    for (int i = 0; i < 65536; i++) lut[i] = (uint16_t)std::min(65535.0, std::round(lin[i] / white * 65535.0));

    std::vector<uint16_t> raw(nSamples);
    parallelFor(nChunks, [&](int c) {
        size_t a = nSamples * c / nChunks, b = nSamples * (c + 1) / nChunks;
        for (size_t i = a; i < b; i++) raw[i] = lut[src.px[i]];
    });

    // --- Anamorphic desqueeze. By default the data itself is stretched, which every program
    //     shows correctly. In tag-only mode the data stays as shot and DefaultScale (below) asks
    //     the raw converter to do the stretch.
    int RW = W;                      // width of the stored raw image
    if (opt.desqueeze > 1.0 && !opt.desqueezeTagOnly) raw = stretchRawX(raw, W, H, opt.desqueeze, RW);
    const size_t rawSamples = (size_t)RW * H * 3;

    // --- Preview (8-bit sRGB) for file browsers.
    Image8 preview = stretchX(renderDisplay(src, std::max(1, (int)std::lround(std::max(W * opt.desqueeze, (double)H) / 1024.0)), lin),
                              opt.desqueeze);
    const int tw = preview.w, th = preview.h;
    const std::vector<uint8_t>& thumb = preview.px;

    // --- Raw image data: lossless-JPEG tiles, or one uncompressed strip.
    const int TILE = 512;
    int tilesX = (RW + TILE - 1) / TILE, tilesY = (H + TILE - 1) / TILE;
    std::vector<std::vector<uint8_t>> tiles;
    if (!opt.uncompressed) {
        tiles.resize((size_t)tilesX * tilesY);
        parallelFor((int)tiles.size(), [&](int i) {
            tiles[i] = encodeLosslessJpegTile(raw.data(), RW, H, (i % tilesX) * TILE, (i / tilesX) * TILE, TILE, TILE);
        });
    }

    // --- Metadata.
    std::string model = clip.get("Camera Model");
    if (model.empty()) model = "RED";
    std::string upper = model;
    for (auto& ch : upper) ch = (char)toupper((unsigned char)ch);
    std::string make = upper.rfind("NIKON", 0) == 0 ? "NIKON" : "RED";
    // Deliberately not the plain camera name: raw converters pick camera-specific colour profiles
    // by this string, and those profiles expect native sensor data, not REDWideGamutRGB.
    std::string uniqueModel = model + " R3D (REDWideGamutRGB)";
    std::string clipName = fs::path(clip.path).filename().string();

    const FrameMeta* fm = clip.frames.empty() ? nullptr : &clip.frames[frame];
    double aperture = fm && fm->aperture > 0 ? fm->aperture : firstNumber(clip.get("Aperture"));
    double focal = fm && fm->focalLength > 0 ? fm->focalLength : firstNumber(clip.get("Focal Length"));
    double focusMm = fm && fm->focusDistance > 0 ? fm->focusDistance : firstNumber(clip.get("Focus Distance"));
    int iso = opt.iso > 0 ? opt.iso : atoi(clip.get("ISO").c_str());
    std::string kelvin = opt.kelvin > 0 ? std::to_string(opt.kelvin) : clip.get("Kelvin");
    double shutterDen = atof(clip.get("Shutter (1/sec)").c_str());

    std::string desc = clipName + " frame " + std::to_string(frame);
    if (fm && !fm->tc.empty()) desc += ", TC " + fm->tc;
    if (iso > 0) desc += ", ISO " + std::to_string(iso);
    if (!kelvin.empty()) desc += ", WB " + kelvin + "K";
    if (opt.desqueeze > 1.0) desc += ", anamorphic " + squeezeLabel(opt.desqueeze) + (opt.desqueezeTagOnly ? " (not desqueezed)" : " desqueezed");

    std::string dateTime, subSec;
    bool hasDate = frameDateTime(clip, frame, dateTime, subSec);

    Mat3 xyzToRwg = inverse(kRwgToXyz);
    Mat3 forward = mul(bradfordD65toD50(), kRwgToXyz);
    auto flat = [](const Mat3& m) { std::vector<double> v; for (auto& r : m.m) for (double x : r) v.push_back(x); return v; };

    // Offsets are only known once every IFD has been sized, so the IFDs are built twice.
    struct Layout { uint32_t exif = 0, raw = 0, thumb = 0, data = 0; };
    auto build = [&](const Layout& L, Ifd& ifd0, Ifd& exif, Ifd& rawIfd) {
        ifd0 = Ifd(); exif = Ifd(); rawIfd = Ifd();

        // IFD0: preview + camera/colour description shared by the whole file.
        ifd0.longs(254, {1});                                  // NewSubFileType: reduced-resolution preview
        ifd0.longs(256, {(uint32_t)tw});
        ifd0.longs(257, {(uint32_t)th});
        ifd0.shorts(258, {8, 8, 8});
        ifd0.shorts(259, {1});
        ifd0.shorts(262, {2});                                 // RGB
        ifd0.ascii(270, desc);
        ifd0.ascii(271, make);
        ifd0.ascii(272, model);
        ifd0.longs(273, {L.thumb});
        ifd0.shorts(274, {1});
        ifd0.shorts(277, {3});
        ifd0.longs(278, {(uint32_t)th});
        ifd0.longs(279, {(uint32_t)thumb.size()});
        ifd0.shorts(284, {1});
        ifd0.ascii(305, std::string("r3d2dng ") + kVersion);
        if (hasDate) ifd0.ascii(306, dateTime);
        ifd0.longs(330, {L.raw});                              // SubIFDs -> raw image
        ifd0.longs(34665, {L.exif});                           // Exif IFD
        ifd0.bytes(50706, T_BYTE, {1, 4, 0, 0});               // DNGVersion
        ifd0.bytes(50707, T_BYTE, {1, 1, 0, 0});               // DNGBackwardVersion
        ifd0.ascii(50708, uniqueModel);                        // UniqueCameraModel
        ifd0.srationals(50721, flat(xyzToRwg));                // ColorMatrix1 (XYZ -> camera)
        ifd0.rationals(50728, {1, 1, 1});                      // AsShotNeutral: data is white balanced
        ifd0.srationals(50730, {std::log2(white)});            // BaselineExposure
        ifd0.rationals(50731, {1});                            // BaselineNoise
        ifd0.rationals(50732, {1});                            // BaselineSharpness
        if (!clip.get("Camera PIN").empty()) ifd0.ascii(50735, clip.get("Camera PIN"));   // CameraSerialNumber
        ifd0.shorts(50778, {21});                              // CalibrationIlluminant1 = D65
        ifd0.ascii(50827, clipName);                           // OriginalRawFileName
        ifd0.ascii(50936, "REDWideGamutRGB");                  // ProfileName
        ifd0.srationals(50964, flat(forward));                 // ForwardMatrix1 (camera -> XYZ D50)
        if (clip.fps > 0) {                                    // FrameRate (CinemaDNG)
            double ntsc = clip.fps * 1.001;
            if (fabs(ntsc - std::round(ntsc)) < 0.002)
                ifd0.bytes(51044, T_SRATIONAL, [&] { std::vector<uint8_t> d; Ifd::p32(d, (uint32_t)std::lround(ntsc) * 1000); Ifd::p32(d, 1001); return d; }());
            else
                ifd0.srationals(51044, {clip.fps}, 1000);
        }

        // Exif: exposure details.
        if (shutterDen > 0) {                                  // ExposureTime, as 1/N when N is whole
            bool whole = fabs(shutterDen - std::round(shutterDen)) < 1e-6;
            exif.rational(33434, whole ? 1 : 1000, (uint32_t)std::lround(shutterDen * (whole ? 1 : 1000)));
        }
        if (aperture > 0) exif.rationals(33437, {aperture}, 100);
        if (iso > 0) exif.shorts(34855, {(uint32_t)std::min(iso, 65535)});
        exif.bytes(36864, T_UNDEFINED, {'0', '2', '3', '1'});
        if (hasDate) { exif.ascii(36867, dateTime); exif.ascii(37521, subSec); }
        if (focusMm > 0) exif.rationals(37382, {focusMm / 1000.0}, 1000);
        if (focal > 0) exif.rationals(37386, {focal}, 100);
        if (!clip.get("Lens Brand").empty()) exif.ascii(42035, clip.get("Lens Brand"));
        if (!clip.get("Lens Name").empty()) exif.ascii(42036, clip.get("Lens Name"));
        if (!clip.get("Lens Serial Number").empty()) exif.ascii(42037, clip.get("Lens Serial Number"));

        // Raw IFD: the full-resolution linear image.
        rawIfd.longs(254, {0});
        rawIfd.longs(256, {(uint32_t)RW});
        rawIfd.longs(257, {(uint32_t)H});
        rawIfd.shorts(258, {16, 16, 16});
        rawIfd.shorts(259, {opt.uncompressed ? 1u : 7u});      // none / lossless JPEG
        rawIfd.shorts(262, {34892});                           // PhotometricInterpretation = LinearRaw
        rawIfd.shorts(277, {3});
        rawIfd.shorts(284, {1});
        if (opt.uncompressed) {
            rawIfd.longs(273, {L.data});
            rawIfd.longs(278, {(uint32_t)H});
            rawIfd.longs(279, {(uint32_t)(rawSamples * 2)});
        } else {
            std::vector<uint32_t> offs, counts;
            uint32_t pos = L.data;
            for (auto& t : tiles) { offs.push_back(pos); counts.push_back((uint32_t)t.size()); pos += (uint32_t)((t.size() + 1) & ~(size_t)1); }
            rawIfd.longs(322, {(uint32_t)TILE});
            rawIfd.longs(323, {(uint32_t)TILE});
            rawIfd.longs(324, offs);
            rawIfd.longs(325, counts);
        }
        rawIfd.longs(50714, {0, 0, 0});                        // BlackLevel
        rawIfd.longs(50717, {65535, 65535, 65535});            // WhiteLevel
        // DefaultScale (horizontal, vertical): how a raw converter should stretch the image to get
        // square pixels. Used for tag-only desqueeze, where the data is stored as shot.
        if (opt.desqueeze > 1.0 && opt.desqueezeTagOnly) rawIfd.rationals(50718, {opt.desqueeze, 1.0}, 10000);
        else rawIfd.rationals(50718, {1, 1}, 1);
        rawIfd.longs(50719, {0, 0});                           // DefaultCropOrigin
        rawIfd.longs(50720, {(uint32_t)RW, (uint32_t)H});      // DefaultCropSize
        rawIfd.longs(50829, {0, 0, (uint32_t)H, (uint32_t)RW}); // ActiveArea
    };

    Ifd ifd0, exif, rawIfd;
    Layout L;
    build(L, ifd0, exif, rawIfd);
    L.exif = 8 + (uint32_t)ifd0.size();
    L.raw = L.exif + (uint32_t)exif.size();
    L.thumb = L.raw + (uint32_t)rawIfd.size();
    L.data = L.thumb + (uint32_t)((thumb.size() + 1) & ~(size_t)1);
    build(L, ifd0, exif, rawIfd);

    uint64_t total = L.data;
    if (opt.uncompressed) total += rawSamples * 2;
    else for (auto& t : tiles) total += (t.size() + 1) & ~(size_t)1;
    if (total > 0xFFFFFFF0ull) die("frame is too large for a DNG file (over 4 GB)");

    std::string tmpPath = outPath + ".part";
    FILE* f = fopen(tmpPath.c_str(), "wb");
    if (!f) die("cannot write " + outPath + ": " + strerror(errno));
    bool ok = true;
    auto put = [&](const void* p, size_t n) { if (n && fwrite(p, 1, n, f) != n) ok = false; };
    auto pad = [&](size_t n) { if (n & 1) { uint8_t z = 0; put(&z, 1); } };
    const uint8_t header[8] = {'I', 'I', 42, 0, 8, 0, 0, 0};
    put(header, 8);
    auto b0 = ifd0.serialize(8), b1 = exif.serialize(L.exif), b2 = rawIfd.serialize(L.raw);
    put(b0.data(), b0.size()); put(b1.data(), b1.size()); put(b2.data(), b2.size());
    put(thumb.data(), thumb.size()); pad(thumb.size());
    if (opt.uncompressed) put(raw.data(), rawSamples * 2);   // little-endian host (arm64 / x86-64)
    else for (auto& t : tiles) { put(t.data(), t.size()); pad(t.size()); }
    if (fclose(f) != 0) ok = false;
    if (!ok) { remove(tmpPath.c_str()); die("failed while writing " + outPath + " (disk full?)"); }
    std::error_code ec;
    fs::rename(tmpPath, outPath, ec);
    if (ec) { remove(tmpPath.c_str()); die("cannot write " + outPath + ": " + ec.message()); }

    ExportStats st;
    st.whiteLinear = white;
    st.bytes = (size_t)total;
    st.width = RW;
    st.height = H;
    return st;
}

// Write a display-ready 8-bit sRGB TIFF of a decoded frame (used by the app for its viewer).
static void writePreview(const Image16& src, const std::string& outPath, double desqueeze) {
    Image8 img = stretchX(renderDisplay(src, 1, log3g10Table()), desqueeze);
    Ifd ifd;
    ifd.longs(256, {(uint32_t)img.w});
    ifd.longs(257, {(uint32_t)img.h});
    ifd.shorts(258, {8, 8, 8});
    ifd.shorts(259, {1});
    ifd.shorts(262, {2});
    ifd.longs(273, {0});   // strip offset, filled in below once the IFD size is known
    ifd.shorts(277, {3});
    ifd.longs(278, {(uint32_t)img.h});
    ifd.longs(279, {(uint32_t)img.px.size()});
    ifd.shorts(284, {1});
    for (auto& e : ifd.entries)
        if (e.tag == 273) { e.data.clear(); Ifd::p32(e.data, 8 + (uint32_t)ifd.size()); }

    std::string tmpPath = outPath + ".part";
    FILE* f = fopen(tmpPath.c_str(), "wb");
    if (!f) die("cannot write " + outPath + ": " + strerror(errno));
    const uint8_t header[8] = {'I', 'I', 42, 0, 8, 0, 0, 0};
    auto dir = ifd.serialize(8);
    bool ok = fwrite(header, 1, 8, f) == 8 && fwrite(dir.data(), 1, dir.size(), f) == dir.size() &&
              fwrite(img.px.data(), 1, img.px.size(), f) == img.px.size();
    if (fclose(f) != 0) ok = false;
    std::error_code ec;
    if (ok) fs::rename(tmpPath, outPath, ec);
    if (!ok || ec) { remove(tmpPath.c_str()); die("cannot write " + outPath); }
}

static std::string jsonString(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
        else if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += (char)c;
    }
    return o + "\"";
}

// Machine-readable clip description for front ends.
static void printInfoJson(const Clip& c) {
    auto num = [&](const std::string& key) {
        std::string v = c.get(key);
        char b[64];
        snprintf(b, sizeof b, "%g", isNumber(v) ? atof(v.c_str()) : 0.0);
        return std::string(b);
    };
    printf("{\n");
    printf("  \"path\": %s,\n", jsonString(c.path).c_str());
    printf("  \"camera\": %s,\n", jsonString(c.get("Camera Model")).c_str());
    printf("  \"codec\": %s,\n", jsonString(c.get("REDCODE")).c_str());
    printf("  \"lens\": %s,\n", jsonString(c.get("Lens Name")).c_str());
    printf("  \"aperture\": %s,\n", jsonString(c.get("Aperture")).c_str());
    printf("  \"focalLength\": %s,\n", jsonString(c.get("Focal Length")).c_str());
    printf("  \"shutter\": %s,\n", jsonString(c.get("Shutter (1/sec)").empty() ? "" : "1/" + c.get("Shutter (1/sec)")).c_str());
    printf("  \"width\": %d,\n  \"height\": %d,\n  \"frames\": %d,\n  \"fps\": %.6f,\n", c.width, c.height, c.totalFrames, c.fps);
    printf("  \"iso\": %s,\n  \"kelvin\": %s,\n  \"tint\": %s,\n", num("ISO").c_str(), num("Kelvin").c_str(), num("Tint").c_str());
    printf("  \"pixelAspect\": %s,\n", c.get("Pixel Aspect Ratio").empty() ? "1" : num("Pixel Aspect Ratio").c_str());
    printf("  \"timecodes\": [");
    for (size_t i = 0; i < c.frames.size(); i++) printf("%s%s", i ? "," : "", jsonString(c.frames[i].tc).c_str());
    printf("]\n}\n");
}

// ----------------------------------------------------------------------------------------------
// Command line
// ----------------------------------------------------------------------------------------------

static void usage() {
    printf(
        "r3d2dng %s - export frames of a RED .R3D clip as DNG stills\n"
        "\n"
        "Usage:\n"
        "  r3d2dng <clip.R3D> --info\n"
        "  r3d2dng <clip.R3D> [--frame N[,N...]] [--tc TIMECODE] [-o OUTPUT] [options]\n"
        "\n"
        "Choosing frames (the first frame is 0; default is frame 0):\n"
        "  -f, --frame LIST     frame numbers and ranges, e.g.  120   or  0,48,96   or  100-104\n"
        "  -t, --tc TIMECODE    frame at this timecode, e.g. 00:00:21:08 (as listed by --info)\n"
        "\n"
        "Output:\n"
        "  -o, --out PATH       a .dng file name (single frame) or a folder; default: current folder,\n"
        "                       files are named <clip>_<frame>.dng\n"
        "      --force          overwrite existing files\n"
        "      --uncompressed   store the image without lossless compression (larger files)\n"
        "\n"
        "Development (defaults are the clip's as-shot values):\n"
        "      --kelvin K       white balance colour temperature\n"
        "      --tint T         white balance tint\n"
        "      --iso N          ISO; only shifts the default brightness, the stored data is the same\n"
        "      --chroma-nr      let REDline apply its chroma noise reduction (off by default so the\n"
        "                       data stays as unprocessed as possible)\n"
        "\n"
        "Anamorphic footage:\n"
        "      --desqueeze F    lens squeeze factor: 1.25, 1.3, 1.33, 1.5, 1.6, 1.65, 1.8 or 2 (any value\n"
        "                       from 1 to 4 is accepted), or auto to use the one recorded in the clip.\n"
        "                       The image is stretched horizontally to its true proportions\n"
        "      --desqueeze-mode M\n"
        "                       resample (default): stretch the stored pixels, which every program\n"
        "                       shows correctly;  tag: store the pixels as shot and only record the\n"
        "                       stretch in the DNG (DefaultScale), for raw converters that apply it\n"
        "\n"
        "Other:\n"
        "      --info           print clip information and exit (add --json for machine-readable output)\n"
        "      --preview FILE   instead of a DNG, write a quick display-ready TIFF of one frame\n"
        "      --preview-res R  preview size: half, quarter (default) or eighth of the clip resolution\n"
        "      --redline PATH   path to RED's REDline tool (default: REDCINE-X PRO install, or $REDLINE)\n"
        "  -q, --quiet          only print errors\n"
        "  -h, --help           this text\n",
        kVersion);
}

static void parseFrameList(const std::string& s, std::vector<int>& out) {
    for (auto& part : split(s, ',')) {
        std::string p = trim(part);
        if (p.empty()) continue;
        size_t dash = p.find('-', 1);
        auto isNum = [](const std::string& x) { return !x.empty() && x.find_first_not_of("0123456789") == std::string::npos; };
        if (dash == std::string::npos) {
            if (!isNum(p)) die("invalid frame number '" + p + "'");
            out.push_back(atoi(p.c_str()));
        } else {
            std::string a = trim(p.substr(0, dash)), b = trim(p.substr(dash + 1));
            if (!isNum(a) || !isNum(b) || atoi(a.c_str()) > atoi(b.c_str())) die("invalid frame range '" + p + "'");
            for (int i = atoi(a.c_str()); i <= atoi(b.c_str()); i++) out.push_back(i);
        }
    }
}

static int frameForTimecode(const Clip& clip, const std::string& tc) {
    if (clip.frames.empty()) die("this clip has no per-frame timecode table; use --frame instead");
    for (size_t i = 0; i < clip.frames.size(); i++) if (clip.frames[i].tc == tc) return (int)i;
    std::string want = digitsOnly(tc);
    for (size_t i = 0; i < clip.frames.size(); i++) if (digitsOnly(clip.frames[i].tc) == want) return (int)i;
    die("timecode " + tc + " is not in this clip (it runs from " + clip.frames.front().tc + " to " + clip.frames.back().tc + ")");
}

int main(int argc, char** argv) {
    Options opt;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto value = [&]() -> std::string {
            if (i + 1 >= argc) die("option " + a + " needs a value");
            return argv[++i];
        };
        if (a == "-h" || a == "--help") { usage(); return 0; }
        else if (a == "--info") opt.info = true;
        else if (a == "-f" || a == "--frame" || a == "--frames") parseFrameList(value(), opt.frames);
        else if (a == "-t" || a == "--tc" || a == "--timecode") opt.timecodes.push_back(value());
        else if (a == "-o" || a == "--out" || a == "--output") opt.output = value();
        else if (a == "--force") opt.force = true;
        else if (a == "--uncompressed") opt.uncompressed = true;
        else if (a == "--kelvin") opt.kelvin = atoi(value().c_str());
        else if (a == "--tint") { opt.tint = atof(value().c_str()); opt.hasTint = true; }
        else if (a == "--iso") opt.iso = atoi(value().c_str());
        else if (a == "--chroma-nr") opt.chromaNR = true;
        else if (a == "--desqueeze") {
            opt.desqueezeArg = value();
            if (opt.desqueezeArg != "auto" && parseSqueeze(opt.desqueezeArg) == 0)
                die("--desqueeze takes a squeeze factor from 1 to 4 (for example 1.33, 1.5, 1.8 or 2), auto or none");
        }
        else if (a == "--desqueeze-mode") {
            std::string v = value();
            if (v != "resample" && v != "tag") die("--desqueeze-mode must be resample or tag");
            opt.desqueezeTagOnly = v == "tag";
        }
        else if (a == "--json") opt.json = true;
        else if (a == "--preview") opt.preview = value();
        else if (a == "--preview-res") {
            std::string v = value();
            opt.previewRes = v == "half" ? 2 : v == "quarter" ? 4 : v == "eighth" ? 8 : 0;
            if (!opt.previewRes) die("--preview-res must be half, quarter or eighth");
        }
        else if (a == "--redline") opt.redline = value();
        else if (a == "-q" || a == "--quiet") opt.quiet = true;
        else if (a.size() > 1 && a[0] == '-') die("unknown option " + a + " (try --help)");
        else if (opt.input.empty()) opt.input = a;
        else die("only one clip can be given (unexpected argument '" + a + "')");
    }
    if (opt.input.empty()) { usage(); return 1; }
    if (!fs::exists(opt.input)) die("no such file: " + opt.input);
    opt.input = fs::absolute(opt.input).string();

    // Locate REDline.
    if (opt.redline.empty()) {
        const char* env = getenv("REDLINE");
        if (env && *env) opt.redline = env;
        else if (fs::exists(kDefaultRedline)) opt.redline = kDefaultRedline;
        else opt.redline = "REDline";   // hope it is on the PATH
    }
    if (opt.redline.find('/') != std::string::npos && !fs::exists(opt.redline))
        die("REDline not found at " + opt.redline +
            "\nInstall REDCINE-X PRO (free from red.com) or pass --redline /path/to/REDline");

    // A preview with every development value given needs no metadata at all, which saves two
    // REDline launches per preview; that is what keeps scrubbing in the app responsive.
    Clip clip;
    bool autoDesqueeze = opt.desqueezeArg == "auto";
    if (!opt.preview.empty() && opt.iso > 0 && opt.kelvin > 0 && opt.hasTint && !autoDesqueeze) {
        clip.path = opt.input;
        clip.redline = opt.redline;
        clip.totalFrames = INT_MAX;
    } else {
        clip = loadClip(opt.redline, opt.input, opt.preview.empty());
    }
    if (opt.info) { if (opt.json) printInfoJson(clip); else printInfo(clip); return 0; }

    if (autoDesqueeze) {
        double par = atof(clip.get("Pixel Aspect Ratio").c_str());
        opt.desqueeze = par >= 1.0 && par <= 4.0 ? par : 1.0;
    } else if (!opt.desqueezeArg.empty()) {
        opt.desqueeze = parseSqueeze(opt.desqueezeArg);
    }

    std::vector<int> frames = opt.frames;
    for (auto& tc : opt.timecodes) frames.push_back(frameForTimecode(clip, tc));
    if (frames.empty()) frames.push_back(0);
    {   // de-duplicate, keep order
        std::set<int> seen;
        std::vector<int> u;
        for (int f : frames) if (seen.insert(f).second) u.push_back(f);
        frames = u;
    }
    for (int f : frames)
        if (f < 0 || f >= clip.totalFrames)
            die("frame " + std::to_string(f) + " is out of range; this clip has frames 0 to " + std::to_string(clip.totalFrames - 1));

    auto makeTemp = [] {   // folder for REDline's intermediate TIFF, removed on exit
        std::string tmpl = (fs::temp_directory_path() / "r3d2dng.XXXXXX").string();
        if (!mkdtemp(tmpl.data())) die("cannot create a temporary folder");
        gTempDir = tmpl;
        atexit(cleanupTemp);
        signal(SIGINT, onSignal);
        signal(SIGTERM, onSignal);
    };

    if (!opt.preview.empty()) {
        if (frames.size() != 1) die("--preview takes exactly one frame");
        makeTemp();
        Image16 img = readTiff16(decodeFrame(clip, opt, frames[0], gTempDir, opt.previewRes));
        writePreview(img, opt.preview, opt.desqueeze);
        return 0;
    }

    // Work out output paths.
    std::string stem = fs::path(clip.path).stem().string();
    fs::path outDir = ".";
    std::string singleFile;
    if (!opt.output.empty()) {
        std::string ext = fs::path(opt.output).extension().string();
        for (auto& ch : ext) ch = (char)tolower((unsigned char)ch);
        if (ext == ".dng") {
            if (frames.size() != 1) die("-o names a single .dng file but several frames were requested; give a folder instead");
            singleFile = opt.output;
        } else {
            outDir = opt.output;
            std::error_code ec;
            fs::create_directories(outDir, ec);
            if (ec) die("cannot create folder " + opt.output + ": " + ec.message());
        }
    }
    std::vector<std::string> outPaths;
    for (int f : frames) {
        char name[32];
        snprintf(name, sizeof name, "_%06d.dng", f);
        std::string p = singleFile.empty() ? (outDir / (stem + name)).string() : singleFile;
        if (!opt.force && fs::exists(p)) die(p + " already exists (use --force to overwrite)");
        outPaths.push_back(p);
    }

    makeTemp();
    for (size_t i = 0; i < frames.size(); i++) {
        int frame = frames[i];
        if (!opt.quiet) {
            std::string tc = clip.frames.empty() ? "" : "  TC " + clip.frames[frame].tc;
            printf("frame %d%s  ->  %s\n", frame, tc.c_str(), outPaths[i].c_str());
            fflush(stdout);
        }
        std::string tiff = decodeFrame(clip, opt, frame, gTempDir);
        Image16 img = readTiff16(tiff);
        fs::remove(tiff);
        ExportStats st = writeDng(clip, opt, frame, img, outPaths[i]);
        if (!opt.quiet)
            printf("    %d x %d, 16-bit linear, %.1f MB, brightest value %.1f stops above mid grey\n",
                   st.width, st.height, st.bytes / 1e6, std::log2(st.whiteLinear / 0.18));
        if (!opt.quiet && opt.desqueeze > 1.0) {
            if (opt.desqueezeTagOnly)
                printf("    anamorphic %s: stored as shot; raw converters that follow DefaultScale show it as %ld x %d\n",
                       squeezeLabel(opt.desqueeze).c_str(), std::lround(img.w * opt.desqueeze), img.h);
            else
                printf("    anamorphic %s: desqueezed from %d x %d\n", squeezeLabel(opt.desqueeze).c_str(), img.w, img.h);
        }
    }
    return 0;
}
