#include "demolition.hpp"

#include <nlohmann/json.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <fstream>
#include <limits>
#include <numbers>
#include <numeric>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace venn {
namespace {

using Json = nlohmann::json;
using Vec2 = std::array<double, 2>;
using Vec3 = std::array<double, 3>;
using Span = std::array<Vec2, 3>;

constexpr double eps = 1e-6;
constexpr double epsJoinery = 1e-5;
constexpr double maxSpan = 3.0;
constexpr double stepJoinery = 0.16;
constexpr double fineJoinery = 0.085;
constexpr double arris = 0.007;
constexpr double smoothCos = 0.76604444311897801; // cos(40°)
constexpr double inf = std::numeric_limits<double>::infinity();
constexpr uint64_t packageHeadBytes = 262144;
constexpr std::string_view prepareHint =
    "Prepare de novo com ./engine/run build ou ./engine/run works occurrence prepare <id>";

// --- SHA-512 (FIPS 180-4) ---

constexpr std::array<uint64_t, 8> sha512Init = {
    0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
    0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL,
};

constexpr std::array<uint64_t, 80> sha512K = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL,
};

uint64_t rotr64(uint64_t x, unsigned n) { return (x >> n) | (x << (64 - n)); }

uint64_t loadBe64(const uint8_t* p) {
    return (uint64_t(p[0]) << 56) | (uint64_t(p[1]) << 48) | (uint64_t(p[2]) << 40) | (uint64_t(p[3]) << 32) |
           (uint64_t(p[4]) << 24) | (uint64_t(p[5]) << 16) | (uint64_t(p[6]) << 8) | uint64_t(p[7]);
}

void storeBe64(uint8_t* p, uint64_t v) {
    for (int i = 7; i >= 0; --i) {
        p[i] = uint8_t(v & 0xffU);
        v >>= 8;
    }
}

struct Sha512 {
    std::array<uint64_t, 8> h = sha512Init;
    std::array<uint8_t, 128> buf{};
    size_t bufLen = 0;
    uint64_t totalLow = 0, totalHigh = 0;

    void compress(const uint8_t* block) {
        std::array<uint64_t, 80> w{};
        for (int i = 0; i < 16; ++i) w[i] = loadBe64(block + i * 8);
        for (int i = 16; i < 80; ++i) {
            const uint64_t s0 = rotr64(w[i - 15], 1) ^ rotr64(w[i - 15], 8) ^ (w[i - 15] >> 7);
            const uint64_t s1 = rotr64(w[i - 2], 19) ^ rotr64(w[i - 2], 61) ^ (w[i - 2] >> 6);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint64_t a = h[0], b = h[1], c = h[2], d = h[3];
        uint64_t e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 80; ++i) {
            const uint64_t S1 = rotr64(e, 14) ^ rotr64(e, 18) ^ rotr64(e, 41);
            const uint64_t ch = (e & f) ^ ((~e) & g);
            const uint64_t temp1 = hh + S1 + ch + sha512K[i] + w[i];
            const uint64_t S0 = rotr64(a, 28) ^ rotr64(a, 34) ^ rotr64(a, 39);
            const uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint64_t temp2 = S0 + maj;
            hh = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    void update(const uint8_t* data, size_t len) {
        const uint64_t bitLow = uint64_t(len) << 3;
        const uint64_t bitHigh = uint64_t(len) >> 61;
        totalLow += bitLow;
        if (totalLow < bitLow) ++totalHigh;
        totalHigh += bitHigh;
        while (len > 0) {
            const size_t take = std::min(len, 128 - bufLen);
            std::copy_n(data, take, buf.begin() + bufLen);
            bufLen += take;
            data += take;
            len -= take;
            if (bufLen == 128) {
                compress(buf.data());
                bufLen = 0;
            }
        }
    }

    std::array<uint8_t, 64> finish() {
        buf[bufLen++] = 0x80;
        if (bufLen > 112) {
            std::fill(buf.begin() + bufLen, buf.end(), 0);
            compress(buf.data());
            bufLen = 0;
        }
        std::fill(buf.begin() + bufLen, buf.begin() + 112, 0);
        storeBe64(buf.data() + 112, totalHigh);
        storeBe64(buf.data() + 120, totalLow);
        compress(buf.data());
        std::array<uint8_t, 64> out{};
        for (int i = 0; i < 8; ++i) storeBe64(out.data() + i * 8, h[i]);
        return out;
    }
};

std::array<uint8_t, 64> sha512Bytes(const uint8_t* data, size_t len) {
    Sha512 hasher;
    hasher.update(data, len);
    return hasher.finish();
}

std::string hexLower(std::span<const uint8_t> bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (uint8_t b : bytes) {
        out.push_back(digits[b >> 4]);
        out.push_back(digits[b & 0xf]);
    }
    return out;
}

std::string packageDigest(uint64_t size, std::span<const uint8_t> head) {
    std::array<uint8_t, 8> le{};
    for (int i = 0; i < 8; ++i) le[i] = uint8_t((size >> (i * 8)) & 0xffU);
    Sha512 hasher;
    hasher.update(le.data(), le.size());
    hasher.update(head.data(), head.size());
    const auto sum = hasher.finish();
    return hexLower(sum);
}

// --- PRNG idêntico ao random.Random(str) do CPython 3 ---

class PyRandom {
    static constexpr int N = 624;
    static constexpr int M = 397;
    static constexpr uint32_t matrixA = 0x9908b0dfU;
    static constexpr uint32_t upperMask = 0x80000000U;
    static constexpr uint32_t lowerMask = 0x7fffffffU;
    std::array<uint32_t, N> mt{};
    int index = N + 1;

    void initGenrand(uint32_t s) {
        mt[0] = s;
        for (index = 1; index < N; ++index)
            mt[index] = 1812433253U * (mt[index - 1] ^ (mt[index - 1] >> 30)) + uint32_t(index);
    }

    void initByArray(const std::vector<uint32_t>& key) {
        initGenrand(19650218U);
        int i = 1, j = 0;
        const int keyLen = int(key.size());
        int k = N > keyLen ? N : keyLen;
        for (; k; --k) {
            mt[i] = (mt[i] ^ ((mt[i - 1] ^ (mt[i - 1] >> 30)) * 1664525U)) + key[j] + uint32_t(j);
            ++i;
            ++j;
            if (i >= N) {
                mt[0] = mt[N - 1];
                i = 1;
            }
            if (j >= keyLen) j = 0;
        }
        for (k = N - 1; k; --k) {
            mt[i] = (mt[i] ^ ((mt[i - 1] ^ (mt[i - 1] >> 30)) * 1566083941U)) - uint32_t(i);
            ++i;
            if (i >= N) {
                mt[0] = mt[N - 1];
                i = 1;
            }
        }
        mt[0] = 0x80000000U;
    }

    uint32_t nextU32() {
        static constexpr std::array<uint32_t, 2> mag01 = {0x0U, matrixA};
        uint32_t y;
        if (index >= N) {
            int kk;
            for (kk = 0; kk < N - M; ++kk) {
                y = (mt[kk] & upperMask) | (mt[kk + 1] & lowerMask);
                mt[kk] = mt[kk + M] ^ (y >> 1) ^ mag01[y & 0x1U];
            }
            for (; kk < N - 1; ++kk) {
                y = (mt[kk] & upperMask) | (mt[kk + 1] & lowerMask);
                mt[kk] = mt[kk + (M - N)] ^ (y >> 1) ^ mag01[y & 0x1U];
            }
            y = (mt[N - 1] & upperMask) | (mt[0] & lowerMask);
            mt[N - 1] = mt[M - 1] ^ (y >> 1) ^ mag01[y & 0x1U];
            index = 0;
        }
        y = mt[index++];
        y ^= (y >> 11);
        y ^= (y << 7) & 0x9d2c5680U;
        y ^= (y << 15) & 0xefc60000U;
        y ^= (y >> 18);
        return y;
    }

public:
    explicit PyRandom(std::string_view text) {
        std::vector<uint8_t> blob;
        blob.reserve(text.size() + 64);
        for (char c : text) blob.push_back(uint8_t(c));
        const auto digest = sha512Bytes(blob.data(), blob.size());
        blob.insert(blob.end(), digest.begin(), digest.end());

        std::vector<uint32_t> key;
        key.reserve((blob.size() + 3) / 4);
        size_t pos = blob.size();
        while (pos > 0) {
            const size_t take = std::min<size_t>(4, pos);
            const size_t start = pos - take;
            uint32_t word = 0;
            for (size_t i = start; i < pos; ++i) word = (word << 8) | blob[i];
            key.push_back(word);
            pos = start;
        }
        while (key.size() > 1 && key.back() == 0) key.pop_back();
        if (key.empty()) key.push_back(0);
        initByArray(key);
    }

    double random() {
        const uint32_t a = nextU32() >> 5;
        const uint32_t b = nextU32() >> 6;
        return (double(a) * 67108864.0 + double(b)) * (1.0 / 9007199254740992.0);
    }

    double uniform(double lo, double hi) {
        return lo + (hi - lo) * random();
    }
};

int pyRound(double x) {
    const double f = std::floor(x);
    const double diff = x - f;
    if (diff > 0.5) return int(f) + 1;
    if (diff < 0.5) return int(f);
    return (static_cast<int64_t>(f) & 1) ? int(f) + 1 : int(f);
}

std::string formatSeed(int normal, double pa, double pb, double radius) {
    auto fmt4 = [](double v) {
        char buf[64];
        const auto res = std::to_chars(buf, buf + sizeof(buf), v, std::chars_format::fixed, 4);
        if (res.ec != std::errc{}) throw std::runtime_error("Falha ao formatar semente de impacto");
        return std::string(buf, res.ptr);
    };
    return std::to_string(normal) + ' ' + fmt4(pa) + ' ' + fmt4(pb) + ' ' + fmt4(radius);
}

// --- Estruturas internas ---

enum class Kind : uint8_t {
    Foundation, Wall, Floor, Ceiling, Stairs, Rail, Window, Door,
    Pillar, Beam, Boundary, Post, Gate, Switch, Outlet,
};

enum class Core : uint8_t { Wood = 0, Concrete = 1, Metal = 2 };

enum class HitResult : uint8_t {
    NoBreach,
    NoExtraDamage,
    Small,
    Large,
    Rupture,
};

bool isUseless(HitResult r) {
    return r == HitResult::NoBreach || r == HitResult::NoExtraDamage;
}

bool isLoadKind(Kind k) {
    return k == Kind::Wall || k == Kind::Floor || k == Kind::Ceiling ||
           k == Kind::Pillar || k == Kind::Beam || k == Kind::Stairs;
}

bool isCompoundKind(Kind k) {
    return k == Kind::Stairs || k == Kind::Rail || k == Kind::Window ||
           k == Kind::Outlet || k == Kind::Switch;
}

Kind parseKind(const std::string& s) {
    if (s == "foundation") return Kind::Foundation;
    if (s == "wall") return Kind::Wall;
    if (s == "floor") return Kind::Floor;
    if (s == "ceiling") return Kind::Ceiling;
    if (s == "stairs") return Kind::Stairs;
    if (s == "rail") return Kind::Rail;
    if (s == "window") return Kind::Window;
    if (s == "door") return Kind::Door;
    if (s == "pillar") return Kind::Pillar;
    if (s == "beam") return Kind::Beam;
    if (s == "boundary") return Kind::Boundary;
    if (s == "post") return Kind::Post;
    if (s == "gate") return Kind::Gate;
    if (s == "switch") return Kind::Switch;
    if (s == "outlet") return Kind::Outlet;
    throw std::runtime_error("Tipo de entidade desconhecido em casa.estrutura: " + s);
}

struct Material {
    std::string name;
    int32_t layer = -1;
    double meters = 1.0;
    uint8_t family = 0;
    uint8_t pattern = 0; // 0: outro, 1: wood, 2: engraving
};

struct ProfileSpec {
    uint8_t name = 0; // 0: rodape, 1: cimalha, 2: rodameio, 3: guarnicao
    std::array<int, 2> out{0, 1};
    std::array<int, 2> up{1, 1};
    std::array<Vec2, 2> ends{{{0.0, 0.0}, {0.0, 0.0}}};
    Vec3 of{};
    bool operator==(const ProfileSpec&) const = default;
};

struct PanelSpec {
    uint8_t name = 0; // 0: lambri, 1: porta
    std::array<int, 2> out{0, 1};
    Vec3 of{};
    bool operator==(const PanelSpec&) const = default;
};

struct Box {
    Vec3 center{};
    Vec3 size{};
    uint32_t mat = 0;
    bool solid = false;
    bool wallCore = false;
    bool motion = false;
    int8_t grain = -1;
    double bevel = 0.0;
    bool hasProfile = false;
    bool hasPanel = false;
    ProfileSpec profile{};
    PanelSpec panel{};
    bool operator==(const Box&) const = default;
};

struct Opening {
    Vec3 center{};
    Vec3 size{};
};

struct EntityDef {
    std::string id;
    Kind kind = Kind::Wall;
    std::vector<int32_t> supports;
    int32_t mount = -1;
    Core core = Core::Wood;
    int32_t floor = 0;
    double thickness = 0.0;
    Vec2 a{}, b{};
    Opening opening{};
    std::array<double, 4> rect{};
    double feet = 0.0;
};

struct Pane {
    Vec3 center{}, h{}, v{};
};

struct HouseBase {
    std::string id;
    int32_t foundation = -1;
    std::vector<EntityDef> entities;
    std::vector<Box> boxes;
    std::vector<std::vector<size_t>> entityBoxes;
    std::vector<Pane> panes;
};

struct Hit {
    int32_t entity = -1;
    double x = 0.0, z = 0.0, height = 0.0;
    int32_t pd = 5;
    double radius = 0.46;
    int32_t side = 1;
};

struct HitRecord {
    Hit hit{};
    HitResult result = HitResult::NoBreach;
    bool operator==(const HitRecord& o) const {
        return hit.entity == o.hit.entity && hit.x == o.hit.x && hit.z == o.hit.z &&
               hit.height == o.hit.height && hit.pd == o.hit.pd && hit.radius == o.hit.radius &&
               hit.side == o.hit.side && result == o.result;
    }
};

struct HouseState {
    std::vector<Box> boxes;
    std::vector<std::vector<size_t>> entityBoxes;
    std::vector<uint8_t> entityAlive;
    std::vector<uint8_t> paneAlive;
    std::vector<HitRecord> damageHits;
    std::vector<int32_t> unsupported; // ordenado e deduplicado
};

uint64_t normBits(double v) {
    return std::bit_cast<uint64_t>(v == 0.0 ? 0.0 : v);
}

struct StaticKey {
    std::array<uint64_t, 6> bits{};
    uint32_t mat = 0;
    bool solid = false;
    bool operator==(const StaticKey&) const = default;
};

struct StaticKeyHash {
    size_t operator()(const StaticKey& k) const noexcept {
        size_t h = 14695981039346656037ULL;
        auto mix = [&](uint64_t v) {
            h ^= v;
            h *= 1099511628211ULL;
        };
        for (uint64_t b : k.bits) mix(b);
        mix(k.mat);
        mix(k.solid ? 1U : 0U);
        return h;
    }
};

StaticKey makeStaticKey(const Box& b) {
    return StaticKey{
        {normBits(b.center[0]), normBits(b.center[1]), normBits(b.center[2]),
         normBits(b.size[0]), normBits(b.size[1]), normBits(b.size[2])},
        b.mat,
        b.solid,
    };
}

struct StaticEntry {
    uint32_t batch = 0;
    int32_t body = -1;
};

// --- Geometria de caixas (damage / fracture) ---

Span boxBounds(const Box& b) {
    return Span{{
        {b.center[0] - b.size[0] / 2.0, b.center[0] + b.size[0] / 2.0},
        {b.center[1] - b.size[1] / 2.0, b.center[1] + b.size[1] / 2.0},
        {b.center[2] - b.size[2] / 2.0, b.center[2] + b.size[2] / 2.0},
    }};
}

bool spanIntersectsXZ(const Span& a, const Span& b) {
    return (std::min(a[0][1], b[0][1]) - std::max(a[0][0], b[0][0]) > eps) &&
           (std::min(a[2][1], b[2][1]) - std::max(a[2][0], b[2][0]) > eps);
}

bool pointInside(const Vec3& p, const Span& vol, std::span<const int> axes) {
    for (int i : axes) {
        if (!(vol[i][0] - eps <= p[i] && p[i] <= vol[i][1] + eps)) return false;
    }
    return true;
}

bool overlapAxes(const Span& a, const Span& b, std::span<const int> axes, Span& out) {
    out = a;
    for (int i : axes) {
        const double lo = std::max(a[i][0], b[i][0]);
        const double hi = std::min(a[i][1], b[i][1]);
        if (hi - lo <= eps) return false;
        out[i] = {lo, hi};
    }
    return true;
}

Vec3 overlapLengths(const Span& a, const Span& b) {
    return {
        std::min(a[0][1], b[0][1]) - std::max(a[0][0], b[0][0]),
        std::min(a[1][1], b[1][1]) - std::max(a[1][0], b[1][0]),
        std::min(a[2][1], b[2][1]) - std::max(a[2][0], b[2][0]),
    };
}

bool spansTouch(const Span& a, const Span& b) {
    const Vec3 ov = overlapLengths(a, b);
    const double minOv = std::min({ov[0], ov[1], ov[2]});
    const int pos = (ov[0] > eps) + (ov[1] > eps) + (ov[2] > eps);
    return minOv >= -eps && pos >= 2;
}

std::vector<Box> subtractBox(const Box& box, const Span& cut) {
    const Span span = boxBounds(box);
    Span overlap{};
    constexpr std::array<int, 3> allAxes{0, 1, 2};
    if (!overlapAxes(span, cut, allAxes, overlap)) return {box};
    Span middle = span;
    std::vector<Box> pieces;
    for (int i = 0; i < 3; ++i) {
        const double lo = overlap[i][0], hi = overlap[i][1];
        const double start = middle[i][0], end = middle[i][1];
        const std::array<Vec2, 2> ranges{{{start, lo}, {hi, end}}};
        for (const auto& [a, b] : ranges) {
            if (b - a > eps) {
                Span part = middle;
                part[i] = {a, b};
                Box piece = box;
                for (int k = 0; k < 3; ++k) {
                    piece.center[k] = (part[k][0] + part[k][1]) / 2.0;
                    piece.size[k] = part[k][1] - part[k][0];
                }
                pieces.push_back(piece);
            }
        }
        middle[i] = {lo, hi};
    }
    return pieces;
}

bool cutEntity(const HouseBase& base, int32_t entityIdx, const std::vector<Span>& cuts,
               std::unordered_map<size_t, std::vector<Box>>& edits) {
    bool changed = false;
    for (size_t origIdx : base.entityBoxes[entityIdx]) {
        const auto it = edits.find(origIdx);
        std::vector<Box> before;
        if (it != edits.end()) before = it->second;
        else before.push_back(base.boxes[origIdx]);
        std::vector<Box> after = before;
        bool anyCut = false;
        for (const Span& cut : cuts) {
            std::vector<Box> next;
            for (const Box& fragment : after) {
                Span ov{};
                constexpr std::array<int, 3> allAxes{0, 1, 2};
                if (!overlapAxes(boxBounds(fragment), cut, allAxes, ov)) {
                    next.push_back(fragment);
                } else {
                    anyCut = true;
                    auto sub = subtractBox(fragment, cut);
                    next.insert(next.end(), sub.begin(), sub.end());
                }
            }
            after = std::move(next);
        }
        if (anyCut) {
            edits[origIdx] = std::move(after);
            changed = true;
        }
    }
    return changed;
}

std::vector<Span> diskCuts(int normal, const Vec3& point, double radius) {
    int a = -1, b = -1;
    for (int i = 0; i < 3; ++i) {
        if (i == normal) continue;
        if (a < 0) a = i;
        else b = i;
    }
    PyRandom rng(formatSeed(normal, point[a], point[b], radius));
    const int count = std::min(11, std::max(5, pyRound(1.9 * radius / 0.06)));
    std::vector<double> edges(count + 1);
    for (int i = 0; i <= count; ++i) edges[i] = 0.95 * (2.0 * double(i) / double(count) - 1.0);
    std::vector<Span> out;
    out.reserve(count);
    for (int i = 0; i < count; ++i) {
        const double start = edges[i], end = edges[i + 1];
        const double half = radius * std::sqrt(1.0 - std::max(start * start, end * end));
        const double u0 = rng.uniform(0.86, 1.0);
        const double u1 = rng.uniform(0.86, 1.0);
        Span vol{{{-inf, inf}, {-inf, inf}, {-inf, inf}}};
        vol[a] = {point[a] + radius * start, point[a] + radius * end};
        vol[b] = {point[b] - half * u0, point[b] + half * u1};
        out.push_back(vol);
    }
    return out;
}

// --- damage.py ---

struct Surface {
    int32_t entityIdx = -1;
    int normal = 0;
    Vec3 point{};
    double low = 0.0, high = 0.0;
};

int wallNormal(const EntityDef& e) {
    return (e.a[1] == e.b[1]) ? 2 : 0;
}

Surface resolveSurface(const HouseBase& base, const Hit& hit) {
    if (hit.entity < 0 || size_t(hit.entity) >= base.entities.size())
        throw std::runtime_error("Alvo de impacto inválido");
    const EntityDef& e = base.entities[hit.entity];
    if (e.kind != Kind::Wall && e.kind != Kind::Floor)
        throw std::runtime_error("Alvo de impacto inválido");
    if (e.kind == Kind::Wall) {
        const int normal = wallNormal(e);
        const std::array<int, 2> across{2 - normal, 1};
        const std::array<int, 3> allAxes{0, 1, 2};
        const Vec3 point{hit.x, 3.0 * e.floor + hit.height, hit.z};
        const double line = e.a[normal / 2];
        const double low = line - e.thickness / 2.0;
        const double high = line + e.thickness / 2.0;
        if (hit.height >= -eps) {
            bool inCore = false, inAny = false;
            for (size_t bIdx : base.entityBoxes[hit.entity]) {
                const Box& box = base.boxes[bIdx];
                const Span sp = boxBounds(box);
                if (box.wallCore && pointInside(point, sp, across)) inCore = true;
                if (pointInside(point, sp, allAxes)) inAny = true;
            }
            if (inCore && inAny) return {hit.entity, normal, point, low, high};
        }
    } else {
        if (hit.side != 1) throw std::runtime_error("Piso só recebe impacto de cima");
        const double high = 3.0 * e.floor;
        const Vec3 point{hit.x, high, hit.z};
        const std::array<int, 3> allAxes{0, 1, 2};
        if (std::abs(hit.height) <= eps) {
            for (size_t bIdx : base.entityBoxes[hit.entity]) {
                if (pointInside(point, boxBounds(base.boxes[bIdx]), allAxes))
                    return {hit.entity, 1, point, high - e.thickness, high};
            }
        }
    }
    throw std::runtime_error("Ponto fora da superfície maciça");
}

std::array<int, 3> resistanceOf(Core core) {
    switch (core) {
    case Core::Wood: return {1, 2, 3};
    case Core::Concrete: return {2, 4, 5};
    case Core::Metal: return {3, 4, 5};
    }
    return {1, 2, 3};
}

std::vector<int32_t> computeUnsupported(const HouseBase& base,
                                        const std::unordered_map<size_t, std::vector<Box>>& edits) {
    if (edits.empty()) return {};
    const size_t nEnt = base.entities.size();
    std::vector<uint8_t> affected(nEnt, 0);
    for (size_t e = 0; e < nEnt; ++e) {
        for (size_t bIdx : base.entityBoxes[e]) {
            if (edits.contains(bIdx)) {
                affected[e] = 1;
                break;
            }
        }
    }

    auto volumes = [&](size_t e, bool damaged) {
        std::vector<Span> out;
        const EntityDef& ent = base.entities[e];
        for (size_t bIdx : base.entityBoxes[e]) {
            const Box& box = base.boxes[bIdx];
            if (ent.kind == Kind::Wall && !box.wallCore) continue;
            if (damaged) {
                const auto it = edits.find(bIdx);
                if (it != edits.end()) {
                    for (const Box& piece : it->second) out.push_back(boxBounds(piece));
                    continue;
                }
            }
            out.push_back(boxBounds(box));
        }
        return out;
    };

    auto bearing = [&](size_t e, bool damaged, bool top) {
        const std::vector<Span> current = volumes(e, damaged);
        if (current.empty() || base.entities[e].kind != Kind::Wall) return current;
        const std::vector<Span> original = volumes(e, false);
        double foot = inf, crown = -inf;
        for (const Span& sp : original) {
            foot = std::min(foot, sp[1][0]);
            crown = std::max(crown, sp[1][1]);
        }
        std::vector<Span> bases;
        for (const Span& sp : current) {
            if (sp[1][0] <= foot + eps) bases.push_back(sp);
        }
        if (!top) return bases;
        if (!damaged || !affected[e]) {
            std::vector<Span> out;
            for (const Span& sp : current) {
                if (sp[1][1] >= crown - eps) out.push_back(sp);
            }
            return out;
        }
        std::vector<size_t> queue;
        std::vector<uint8_t> seen(current.size(), 0);
        for (size_t i = 0; i < current.size(); ++i) {
            if (current[i][1][0] <= foot + eps) {
                seen[i] = 1;
                queue.push_back(i);
            }
        }
        for (size_t q = 0; q < queue.size(); ++q) {
            const Span& cur = current[queue[q]];
            for (size_t i = 0; i < current.size(); ++i) {
                if (!seen[i] && spansTouch(cur, current[i])) {
                    seen[i] = 1;
                    queue.push_back(i);
                }
            }
        }
        std::vector<Span> out;
        for (size_t i = 0; i < current.size(); ++i) {
            if (seen[i] && current[i][1][1] >= crown - eps) out.push_back(current[i]);
        }
        return out;
    };

    auto carries = [&](int32_t parent, int32_t child) {
        if (!affected[parent] && !affected[child]) return true;
        const auto contacts = bearing(child, true, false);
        if (contacts.empty()) return false;
        if (parent == base.foundation) return true;
        const auto supports = bearing(parent, true, true);
        if (supports.empty()) return false;
        for (const Span& a : supports)
            for (const Span& b : contacts)
                if (spanIntersectsXZ(a, b)) return true;
        const auto origSupports = bearing(parent, false, true);
        const auto origContacts = bearing(child, false, false);
        for (const Span& a : origSupports)
            for (const Span& b : origContacts)
                if (spanIntersectsXZ(a, b)) return false;
        return true;
    };

    std::vector<std::vector<int32_t>> children(nEnt);
    for (size_t c = 0; c < nEnt; ++c) {
        for (int32_t p : base.entities[c].supports) {
            if (carries(p, int32_t(c))) children[p].push_back(int32_t(c));
        }
    }
    std::vector<uint8_t> grounded(nEnt, 0);
    if (base.foundation >= 0) {
        std::deque<int32_t> q;
        grounded[base.foundation] = 1;
        q.push_back(base.foundation);
        while (!q.empty()) {
            const int32_t cur = q.front();
            q.pop_front();
            for (int32_t ch : children[cur]) {
                if (!grounded[ch]) {
                    grounded[ch] = 1;
                    q.push_back(ch);
                }
            }
        }
    }
    std::vector<int32_t> out;
    for (size_t e = 0; e < nEnt; ++e) {
        if (isLoadKind(base.entities[e].kind) && !grounded[e] && !volumes(e, true).empty())
            out.push_back(int32_t(e));
    }
    return out;
}

HouseState makeFreshState(const HouseBase& base) {
    HouseState st;
    st.boxes = base.boxes;
    st.entityBoxes = base.entityBoxes;
    st.entityAlive.assign(base.entities.size(), 1);
    st.paneAlive.assign(base.panes.size(), 1);
    return st;
}

HouseState damageApply(const HouseBase& base, std::span<const Hit> hits) {
    for (const Hit& h : hits) {
        if (!std::isfinite(h.x) || !std::isfinite(h.z) || !std::isfinite(h.height) || !std::isfinite(h.radius))
            throw std::runtime_error("Medida de impacto não finita");
        if (h.pd < 1 || h.pd > 5) throw std::runtime_error("PD fora dos limites");
        if (!(0.05 <= h.radius && h.radius <= 1.5)) throw std::runtime_error("Raio fora dos limites");
        if (h.side != -1 && h.side != 1) throw std::runtime_error("Lado inválido");
    }
    std::vector<Surface> surfaces;
    surfaces.reserve(hits.size());
    for (const Hit& h : hits) surfaces.push_back(resolveSurface(base, h));

    std::unordered_map<int32_t, std::vector<int32_t>> ceilings;
    for (size_t e = 0; e < base.entities.size(); ++e) {
        if (base.entities[e].kind == Kind::Ceiling)
            ceilings[base.entities[e].floor].push_back(int32_t(e));
    }

    std::unordered_map<int32_t, std::vector<Span>> cavities;
    std::unordered_map<size_t, std::vector<Box>> edits;
    std::vector<HitRecord> records;
    records.reserve(hits.size());

    for (size_t i = 0; i < hits.size(); ++i) {
        const Hit& hit = hits[i];
        const Surface& surface = surfaces[i];
        const EntityDef& entity = base.entities[surface.entityIdx];
        const auto [cavity, perforation, rupture] = resistanceOf(entity.core);
        HitResult result = HitResult::NoBreach;
        if (hit.pd >= cavity) {
            const auto disk = diskCuts(surface.normal, surface.point, hit.radius);
            std::vector<Span> through;
            std::vector<Span> shallow;
            if (hit.pd >= perforation) {
                through = disk;
            } else {
                if (entity.core == Core::Wood) {
                    auto& prev = cavities[hit.entity];
                    constexpr std::array<int, 3> allAxes{0, 1, 2};
                    for (const Span& cur : disk) {
                        for (const Span& pr : prev) {
                            Span ov{};
                            if (overlapAxes(cur, pr, allAxes, ov)) through.push_back(ov);
                        }
                    }
                    prev.insert(prev.end(), disk.begin(), disk.end());
                }
                const double fraction = (entity.core == Core::Wood) ? 0.55 : 0.25 + 0.15 * double(hit.pd - cavity);
                const double bite = (surface.high - surface.low) * fraction;
                const Vec2 depth = (hit.side == 1) ? Vec2{surface.high - bite, inf} : Vec2{-inf, surface.low + bite};
                shallow.reserve(disk.size());
                for (Span vol : disk) {
                    vol[surface.normal] = depth;
                    shallow.push_back(vol);
                }
            }
            bool opened = !through.empty() && cutEntity(base, surface.entityIdx, through, edits);
            const bool chipped = !shallow.empty() && cutEntity(base, surface.entityIdx, shallow, edits);
            if (!through.empty() && entity.kind == Kind::Floor) {
                constexpr std::array<int, 2> xz{0, 2};
                std::vector<Span> footprint;
                for (const Span& cut : through) {
                    for (size_t bIdx : base.entityBoxes[surface.entityIdx]) {
                        Span ov{};
                        if (overlapAxes(cut, boxBounds(base.boxes[bIdx]), xz, ov))
                            footprint.push_back(ov);
                    }
                }
                const auto it = ceilings.find(entity.floor - 1);
                if (it != ceilings.end()) {
                    for (int32_t cIdx : it->second) {
                        const bool cOpened = cutEntity(base, cIdx, footprint, edits);
                        opened = cOpened || opened;
                    }
                }
            }
            if (!(opened || chipped)) result = HitResult::NoExtraDamage;
            else if (hit.pd >= rupture) result = HitResult::Rupture;
            else result = opened ? HitResult::Large : HitResult::Small;
        }
        records.push_back({hit, result});
    }

    auto unsupported = computeUnsupported(base, edits);
    HouseState after = makeFreshState(base);
    if (!edits.empty()) {
        std::vector<Box> newBoxes;
        newBoxes.reserve(base.boxes.size());
        std::vector<std::pair<size_t, size_t>> ranges(base.boxes.size());
        for (size_t bIdx = 0; bIdx < base.boxes.size(); ++bIdx) {
            const size_t start = newBoxes.size();
            const auto it = edits.find(bIdx);
            if (it != edits.end()) {
                newBoxes.insert(newBoxes.end(), it->second.begin(), it->second.end());
            } else {
                newBoxes.push_back(base.boxes[bIdx]);
            }
            ranges[bIdx] = {start, newBoxes.size()};
        }
        after.boxes = std::move(newBoxes);
        for (size_t e = 0; e < base.entities.size(); ++e) {
            std::vector<size_t> ids;
            ids.reserve(base.entityBoxes[e].size());
            for (size_t bIdx : base.entityBoxes[e]) {
                const auto [start, end] = ranges[bIdx];
                for (size_t k = start; k < end; ++k) ids.push_back(k);
            }
            after.entityBoxes[e] = std::move(ids);
        }
    }
    after.damageHits = std::move(records);
    after.unsupported = std::move(unsupported);
    return after;
}

// --- fracture.py ---

using Part = std::pair<uint32_t, Span>;

std::vector<Span> subtractSpan(const Span& span, const Span& cutter) {
    Span intersection{};
    for (int i = 0; i < 3; ++i) {
        const double lo = std::max(span[i][0], cutter[i][0]);
        const double hi = std::min(span[i][1], cutter[i][1]);
        if (hi - lo <= eps) return {span};
        intersection[i] = {lo, hi};
    }
    Span middle = span;
    std::vector<Span> out;
    for (int axis = 0; axis < 3; ++axis) {
        const double lo = intersection[axis][0], hi = intersection[axis][1];
        const double start = middle[axis][0], end = middle[axis][1];
        const std::array<Vec2, 2> ranges{{{start, lo}, {hi, end}}};
        for (const auto& [a, b] : ranges) {
            if (b - a > eps) {
                Span part = middle;
                part[axis] = {a, b};
                out.push_back(part);
            }
        }
        middle[axis] = {lo, hi};
    }
    return out;
}

std::vector<Span> uncovered(const Span& span, const std::vector<Span>& cutters) {
    std::vector<Span> spans{span};
    for (const Span& cut : cutters) {
        std::vector<Span> next;
        for (const Span& rest : spans) {
            auto sub = subtractSpan(rest, cut);
            next.insert(next.end(), sub.begin(), sub.end());
        }
        spans = std::move(next);
        if (spans.empty()) break;
    }
    return spans;
}

void computeLoss(const std::vector<Box>& oldBoxes, const std::vector<Box>& currentBoxes, bool falling,
                 std::vector<Part>& cut, std::vector<Part>& dropped) {
    std::unordered_map<uint32_t, std::vector<Span>> remaining, seen;
    for (const Box& box : currentBoxes) remaining[box.mat].push_back(boxBounds(box));
    for (const Box& box : oldBoxes) {
        const Span sp = boxBounds(box);
        if (std::min({sp[0][1] - sp[0][0], sp[1][1] - sp[1][0], sp[2][1] - sp[2][0]}) <= eps) continue;
        auto& seenMat = seen[box.mat];
        auto& remMat = remaining[box.mat];
        for (const Span& unique : uncovered(sp, seenMat)) {
            auto removed = uncovered(unique, remMat);
            for (const Span& part : removed) cut.push_back({box.mat, part});
            if (falling) {
                for (const Span& part : uncovered(unique, removed)) dropped.push_back({box.mat, part});
            }
            seenMat.push_back(unique);
        }
    }
}

std::vector<std::vector<Part>> groupParts(const std::vector<Part>& parts) {
    std::vector<Part> pending(parts.rbegin(), parts.rend());
    std::vector<std::vector<Part>> groups;
    while (!pending.empty()) {
        std::vector<Part> group;
        group.push_back(pending.back());
        pending.pop_back();
        for (size_t g = 0; g < group.size(); ++g) {
            const Span span = group[g].second;
            std::vector<Part> disconnected;
            for (const Part& part : pending) {
                if (spansTouch(span, part.second)) group.push_back(part);
                else disconnected.push_back(part);
            }
            pending = std::move(disconnected);
        }
        groups.push_back(std::move(group));
    }
    return groups;
}

void splitShards(const std::vector<Part>& group, std::vector<std::vector<Part>>& out) {
    Vec3 low{inf, inf, inf}, high{-inf, -inf, -inf};
    for (const Part& p : group) {
        for (int i = 0; i < 3; ++i) {
            low[i] = std::min(low[i], p.second[i][0]);
            high[i] = std::max(high[i], p.second[i][1]);
        }
    }
    int axis = 0;
    for (int i = 1; i < 3; ++i) {
        if (high[i] - low[i] > high[axis] - low[axis]) axis = i;
    }
    if (high[axis] - low[axis] <= maxSpan) {
        out.push_back(group);
        return;
    }
    const double mid = (low[axis] + high[axis]) * 0.5;
    std::array<std::vector<Part>, 2> sides;
    for (const Part& p : group) {
        const double a = p.second[axis][0], b = p.second[axis][1];
        if (a < mid - eps) {
            Span sp = p.second;
            sp[axis] = {a, std::min(b, mid)};
            sides[0].push_back({p.first, sp});
        }
        if (b > mid + eps) {
            Span sp = p.second;
            sp[axis] = {std::max(a, mid), b};
            sides[1].push_back({p.first, sp});
        }
    }
    for (const auto& side : sides) {
        for (const auto& part : groupParts(side)) splitShards(part, out);
    }
}

bool wallAttaches(const EntityDef& wallDef, const HouseState& state, size_t wallIdx, size_t accIdx,
                  Kind accKind) {
    const int normal = wallNormal(wallDef);
    const bool edgeContact = (accKind == Kind::Window);
    int axA = -1, axB = -1;
    for (int i = 0; i < 3; ++i) {
        if (i == normal) continue;
        if (axA < 0) axA = i;
        else axB = i;
    }
    for (size_t bIdx : state.entityBoxes[wallIdx]) {
        const Box& box = state.boxes[bIdx];
        if (!box.wallCore) continue;
        const Span core = boxBounds(box);
        for (size_t pIdx : state.entityBoxes[accIdx]) {
            const Vec3 lengths = overlapLengths(core, boxBounds(state.boxes[pIdx]));
            const double a = lengths[axA], b = lengths[axB];
            if (lengths[normal] >= -0.025 && std::max(a, b) > eps &&
                std::min(a, b) >= -eps && (edgeContact || std::min(a, b) > eps))
                return true;
        }
    }
    return false;
}

bool paneInOpening(const Pane& pane, const Opening& opening) {
    const int axis = (std::abs(pane.h[0]) > std::abs(pane.h[2])) ? 0 : 2;
    const int normal = 2 - axis;
    return std::abs(opening.center[axis] - pane.center[axis]) <= eps &&
           std::abs(opening.center[1] - pane.center[1]) <= eps &&
           std::abs(opening.center[normal] - pane.center[normal]) <= opening.size[normal] / 2.0 + eps &&
           std::abs(opening.size[axis] - 2.0 * std::abs(pane.h[axis])) <= eps &&
           std::abs(opening.size[1] - 2.0 * std::abs(pane.v[1])) <= eps;
}

Fragment buildFragment(const std::vector<Part>& group, const std::vector<Material>& materials,
                       const EntityDef& entity, const std::vector<Hit>& hits) {
    Fragment frag;
    frag.boxes.reserve(group.size());
    Vec3 weighted{0.0, 0.0, 0.0};
    double total = 0.0;
    for (const auto& [matId, sp] : group) {
        const Material& mat = materials[matId];
        if (mat.layer < 0)
            throw std::runtime_error(entity.id + ": material arrancado ausente do atlas original: " + mat.name);
        const Vec3 center{(sp[0][0] + sp[0][1]) * 0.5, (sp[1][0] + sp[1][1]) * 0.5, (sp[2][0] + sp[2][1]) * 0.5};
        const Vec3 size{sp[0][1] - sp[0][0], sp[1][1] - sp[1][0], sp[2][1] - sp[2][0]};
        const double vol = size[0] * size[1] * size[2];
        total += vol;
        for (int i = 0; i < 3; ++i) weighted[i] += vol * center[i];
        frag.boxes.push_back({
            glm::vec3(float(center[0]), float(center[1]), float(center[2])),
            glm::vec3(float(size[0]), float(size[1]), float(size[2])),
            uint32_t(mat.layer),
        });
    }
    if (!hits.empty()) {
        const Vec3 c{weighted[0] / total, weighted[1] / total, weighted[2] / total};
        const double floorY = 3.0 * entity.floor;
        size_t bestIdx = 0;
        double bestDist = inf;
        for (size_t i = 0; i < hits.size(); ++i) {
            const Hit& h = hits[i];
            const double dx = c[0] - h.x;
            const double dy = c[1] - (floorY + h.height);
            const double dz = c[2] - h.z;
            const double d = std::hypot(dx, dy, dz);
            if (d < bestDist) {
                bestDist = d;
                bestIdx = i;
            }
        }
        const Hit& hit = hits[bestIdx];
        Vec3 vel{0.0, 0.0, 0.0};
        if (entity.kind == Kind::Wall) vel[wallNormal(entity)] = -0.45 * hit.pd * hit.side;
        else vel[1] = -0.25 * hit.pd;
        frag.velocity = glm::vec3(float(vel[0]), float(vel[1]), float(vel[2]));
    }
    return frag;
}

std::vector<Fragment> fractureHouse(const HouseBase& base, const HouseState& before, HouseState& after,
                                    const std::vector<Material>& materials) {
    const size_t nEnt = base.entities.size();
    std::vector<uint8_t> historic(nEnt, 0), falling(nEnt, 0);
    for (int32_t e : before.unsupported) {
        if (!before.entityAlive[e] || before.entityBoxes[e].empty()) {
            historic[e] = 1;
            falling[e] = 1;
        }
    }
    for (int32_t e : after.unsupported) falling[e] = 1;
    for (size_t e = 0; e < nEnt; ++e) {
        if ((!before.entityAlive[e] || before.entityBoxes[e].empty()) &&
            after.entityAlive[e] && !after.entityBoxes[e].empty())
            falling[e] = 1;
    }

    for (size_t e = 0; e < nEnt; ++e) {
        if (!after.entityAlive[e]) continue;
        const EntityDef& ent = base.entities[e];
        if (ent.kind == Kind::Door) {
            falling[e] = 0;
            continue;
        }
        std::vector<int32_t> parents;
        if (ent.kind == Kind::Rail || ent.kind == Kind::Window) parents = ent.supports;
        else if (ent.mount >= 0) parents.push_back(ent.mount);
        if (after.entityBoxes[e].empty() || parents.empty()) continue;

        bool allLost = true;
        for (int32_t p : parents) {
            const bool pHad = before.entityAlive[p] && !before.entityBoxes[p].empty();
            const bool pHas = after.entityAlive[p] && !after.entityBoxes[p].empty();
            if (!(falling[p] || (pHad && !pHas))) {
                allLost = false;
                break;
            }
        }
        if (allLost) {
            falling[e] = 1;
        } else if ((ent.kind == Kind::Window || ent.kind == Kind::Switch || ent.kind == Kind::Outlet) &&
                   before.entityAlive[e] && !before.entityBoxes[e].empty()) {
            const int32_t p = parents[0];
            if (after.entityAlive[p] && before.entityAlive[p] && base.entities[p].kind == Kind::Wall) {
                const bool had = wallAttaches(base.entities[p], before, p, e, ent.kind);
                const bool has = wallAttaches(base.entities[p], after, p, e, ent.kind);
                if (had && !has) falling[e] = 1;
            }
        }
    }

    const auto& prevHits = before.damageHits;
    const auto& repHits = after.damageHits;
    size_t startHit = 0;
    if (repHits.size() >= prevHits.size() &&
        std::equal(prevHits.begin(), prevHits.end(), repHits.begin())) {
        startHit = prevHits.size();
    }
    std::vector<std::vector<Hit>> impacts(nEnt);
    std::unordered_map<int32_t, std::vector<Hit>> floorImpacts;
    for (size_t i = startHit; i < repHits.size(); ++i) {
        const HitRecord& rec = repHits[i];
        if (isUseless(rec.result)) continue;
        impacts[rec.hit.entity].push_back(rec.hit);
        if (after.entityAlive[rec.hit.entity] && base.entities[rec.hit.entity].kind == Kind::Floor)
            floorImpacts[base.entities[rec.hit.entity].floor - 1].push_back(rec.hit);
    }

    std::vector<Fragment> fragments;
    std::vector<Box> oldB, remB;
    for (size_t e = 0; e < nEnt; ++e) {
        if (!before.entityAlive[e] || before.entityBoxes[e].empty()) continue;
        oldB.clear();
        remB.clear();
        for (size_t id : before.entityBoxes[e]) oldB.push_back(before.boxes[id]);
        if (after.entityAlive[e]) {
            for (size_t id : after.entityBoxes[e]) remB.push_back(after.boxes[id]);
        }
        if (!falling[e] && oldB == remB) continue;
        std::vector<Part> cut, dropped;
        computeLoss(oldB, remB, falling[e] != 0, cut, dropped);
        const EntityDef& ent = base.entities[e];
        const auto& relevant = (ent.kind == Kind::Ceiling) ? floorImpacts[ent.floor] : impacts[e];
        for (const auto& group : groupParts(cut)) {
            std::vector<std::vector<Part>> shards;
            splitShards(group, shards);
            for (const auto& sh : shards) fragments.push_back(buildFragment(sh, materials, ent, relevant));
        }
        static const std::vector<Hit> noHits;
        if (!dropped.empty() && isCompoundKind(ent.kind)) {
            fragments.push_back(buildFragment(dropped, materials, ent, noHits));
        } else {
            for (const auto& group : groupParts(dropped)) {
                std::vector<std::vector<Part>> shards;
                splitShards(group, shards);
                for (const auto& sh : shards) fragments.push_back(buildFragment(sh, materials, ent, noHits));
            }
        }
    }

    std::vector<Opening> lostWindows;
    std::vector<uint8_t> removedBoxes(after.boxes.size(), 0);
    bool anyRemoved = false;
    for (size_t e = 0; e < nEnt; ++e) {
        if (!falling[e] || !after.entityAlive[e]) continue;
        for (size_t id : after.entityBoxes[e]) {
            removedBoxes[id] = 1;
            anyRemoved = true;
        }
        if (base.entities[e].kind == Kind::Window) lostWindows.push_back(base.entities[e].opening);
    }
    if (!lostWindows.empty()) {
        for (size_t p = 0; p < base.panes.size(); ++p) {
            if (!after.paneAlive[p]) continue;
            for (const Opening& op : lostWindows) {
                if (paneInOpening(base.panes[p], op)) {
                    after.paneAlive[p] = 0;
                    break;
                }
            }
        }
    }
    if (anyRemoved) {
        std::vector<Box> kept;
        kept.reserve(after.boxes.size());
        std::vector<int32_t> remap(after.boxes.size(), -1);
        for (size_t i = 0; i < after.boxes.size(); ++i) {
            if (!removedBoxes[i]) {
                remap[i] = int32_t(kept.size());
                kept.push_back(after.boxes[i]);
            }
        }
        after.boxes = std::move(kept);
        for (size_t e = 0; e < nEnt; ++e) {
            std::vector<size_t> next;
            next.reserve(after.entityBoxes[e].size());
            for (size_t id : after.entityBoxes[e]) {
                if (remap[id] >= 0) next.push_back(size_t(remap[id]));
            }
            after.entityBoxes[e] = std::move(next);
        }
    }
    for (size_t e = 0; e < nEnt; ++e) {
        if (falling[e] && after.entityAlive[e] && base.entities[e].kind == Kind::Stairs)
            after.entityAlive[e] = 0;
    }
    std::vector<uint8_t> merged(nEnt, 0);
    for (int32_t e : after.unsupported) merged[e] = 1;
    for (size_t e = 0; e < nEnt; ++e) {
        if (historic[e]) merged[e] = 1;
    }
    after.unsupported.clear();
    for (size_t e = 0; e < nEnt; ++e) {
        if (merged[e]) after.unsupported.push_back(int32_t(e));
    }
    return fragments;
}

// --- joinery.py + bake.py (boxMesh / markDetail / navigation) ---

constexpr std::array<Vec2, 10> profileRodape{{
    {1, 0}, {1, .70}, {.93, .73}, {.80, .74}, {.80, .77}, {.72, .84}, {.50, .92}, {.34, .96}, {.30, 1}, {0, 1}
}};
constexpr std::array<Vec2, 13> profileCimalha{{
    {0, 0}, {.12, 0}, {.12, .10}, {.20, .14}, {.26, .24}, {.42, .42}, {.66, .58},
    {.80, .72}, {.84, .84}, {.92, .84}, {.92, .92}, {1, .92}, {1, 1}
}};
constexpr std::array<Vec2, 13> profileRodameio{{
    {0, 0}, {.35, 0}, {.55, .10}, {.62, .28}, {.62, .40}, {.80, .46}, {.95, .56},
    {1, .68}, {1, .80}, {.92, .90}, {.75, .97}, {.55, 1}, {0, 1}
}};
constexpr std::array<Vec2, 13> profileGuarnicao{{
    {0, 0}, {1, 0}, {1, .16}, {.90, .20}, {.72, .24}, {.66, .34}, {.62, .52},
    {.60, .70}, {.70, .76}, {.70, .86}, {.55, .94}, {.45, 1}, {0, 1}
}};
constexpr std::array<Vec2, 7> panelLambri{{
    {0, .009}, {.004, .013}, {.010, .014}, {.016, .011}, {.020, .004}, {.024, .003}, {.050, .008}
}};
constexpr std::array<Vec2, 6> panelPorta{{
    {0, .012}, {.005, .016}, {.013, .013}, {.018, .003}, {.022, .002}, {.058, .010}
}};

std::span<const Vec2> profileCurve(uint8_t id) {
    switch (id) {
    case 0: return profileRodape;
    case 1: return profileCimalha;
    case 2: return profileRodameio;
    case 3: return profileGuarnicao;
    default: throw std::runtime_error("Perfil de marcenaria inválido");
    }
}

std::span<const Vec2> panelCurve(uint8_t id) {
    switch (id) {
    case 0: return panelLambri;
    case 1: return panelPorta;
    default: throw std::runtime_error("Almofada de marcenaria inválida");
    }
}

double joinSpacing(double a, double b) {
    return (std::min(a, b) > 0.24) ? fineJoinery : stepJoinery;
}

struct Frame { int axis, side, u, uSign, v, vSign; };
constexpr std::array<Frame, 6> boxFrames{{
    {0, 1, 2, 1, 1, -1}, {0, -1, 2, -1, 1, -1},
    {1, 1, 0, 1, 2, -1}, {1, -1, 0, 1, 2, 1},
    {2, 1, 0, -1, 1, -1}, {2, -1, 0, 1, 1, -1},
}};

bool alongWood(const Vec3& size, int face, int8_t grain) {
    int u = 0, v = 1;
    if (face == 0) { u = 2; v = 1; }
    else if (face == 1) { u = 0; v = 2; }
    else { u = 0; v = 1; }
    if (grain == u || grain == v) return grain == v;
    return size[v] > size[u];
}

Vec3 axisVec(int axis, double value = 1.0) {
    Vec3 v{0.0, 0.0, 0.0};
    v[axis] = value;
    return v;
}

Vec3 cross3(const Vec3& a, const Vec3& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

double dot3(const Vec3& a, const Vec3& b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

Vec3 sub3(const Vec3& a, const Vec3& b) {
    return {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
}

Vec3 add3(const Vec3& a, const Vec3& b) {
    return {a[0] + b[0], a[1] + b[1], a[2] + b[2]};
}

double linspaceVal(int k, int n, double lo, double hi) {
    if (k == n) return hi;
    return lo + (hi - lo) * double(k) / double(n);
}

struct Grid {
    std::vector<double> u, v;
    std::vector<uint32_t> faces;
};

Grid makeGrid(int nu, int nv) {
    Grid g;
    const size_t total = size_t(nu + 1) * size_t(nv + 1);
    g.u.reserve(total);
    g.v.reserve(total);
    for (int j = 0; j <= nv; ++j) {
        const double tv = linspaceVal(j, nv, -0.5, 0.5);
        for (int i = 0; i <= nu; ++i) {
            g.u.push_back(linspaceVal(i, nu, -0.5, 0.5));
            g.v.push_back(tv);
        }
    }
    g.faces.reserve(size_t(nu) * size_t(nv) * 6);
    for (int j = 0; j < nv; ++j) {
        for (int i = 0; i < nu; ++i) {
            const uint32_t s = uint32_t(j * (nu + 1) + i);
            g.faces.push_back(s);
            g.faces.push_back(s + 1);
            g.faces.push_back(s + uint32_t(nu) + 2);
            g.faces.push_back(s);
            g.faces.push_back(s + uint32_t(nu) + 2);
            g.faces.push_back(s + uint32_t(nu) + 1);
        }
    }
    return g;
}

struct JoinMesh {
    std::vector<Vec3> points;
    std::vector<Vec3> normals;
    std::vector<Vec2> uv;
    std::vector<uint8_t> worn;
    std::vector<uint32_t> indices;
};

class JoinBuilder {
    Vec3 size{};
    uint8_t pattern = 0;
    int8_t grain = -1;
    JoinMesh out;

public:
    JoinBuilder(const Vec3& s, uint8_t pat, int8_t gr) : size(s), pattern(pat), grain(gr) {}

    JoinMesh take() { return std::move(out); }

    void add(const std::vector<Vec3>& pts, const std::vector<Vec3>& nrms,
             const std::vector<std::array<uint32_t, 3>>& tris, bool isWorn,
             const std::vector<Vec2>* customUv, int face) {
        const uint32_t base = uint32_t(out.points.size());
        const size_t n = pts.size();
        out.points.insert(out.points.end(), pts.begin(), pts.end());
        out.normals.insert(out.normals.end(), nrms.begin(), nrms.end());
        out.worn.insert(out.worn.end(), n, isWorn ? 1 : 0);
        if (customUv) {
            out.uv.insert(out.uv.end(), customUv->begin(), customUv->end());
        } else {
            int u = 0, v = 1;
            if (face == 0) { u = 2; v = 1; }
            else if (face == 1) { u = 0; v = 2; }
            else { u = 0; v = 1; }
            const bool swap = (pattern == 1) && alongWood(size, face, grain);
            out.uv.reserve(out.uv.size() + n);
            for (const Vec3& p : pts) {
                const double uu = p[u], vv = -p[v];
                out.uv.push_back(swap ? Vec2{vv, uu} : Vec2{uu, vv});
            }
        }
        out.indices.reserve(out.indices.size() + tris.size() * 3);
        for (const auto& t : tris) {
            const Vec3& a = pts[t[0]];
            const Vec3& b = pts[t[1]];
            const Vec3& c = pts[t[2]];
            const Vec3 nSum = add3(add3(nrms[t[0]], nrms[t[1]]), nrms[t[2]]);
            const bool back = dot3(cross3(sub3(b, a), sub3(c, a)), nSum) < 0.0;
            if (back) {
                out.indices.push_back(base + t[2]);
                out.indices.push_back(base + t[1]);
                out.indices.push_back(base + t[0]);
            } else {
                out.indices.push_back(base + t[0]);
                out.indices.push_back(base + t[1]);
                out.indices.push_back(base + t[2]);
            }
        }
    }

    void strip(const std::vector<Vec3>& first, const std::vector<Vec3>& last,
               const Vec3& n0, const Vec3& n1, bool isWorn,
               const std::vector<Vec2>* customUv, int face) {
        const size_t n = first.size();
        std::vector<Vec3> pts;
        pts.reserve(2 * n);
        pts.insert(pts.end(), first.begin(), first.end());
        pts.insert(pts.end(), last.begin(), last.end());
        std::vector<Vec3> nrms;
        nrms.reserve(2 * n);
        nrms.insert(nrms.end(), n, n0);
        nrms.insert(nrms.end(), n, n1);
        std::vector<std::array<uint32_t, 3>> tris;
        tris.reserve(2 * (n - 1));
        for (size_t i = 0; i + 1 < n; ++i)
            tris.push_back({uint32_t(i), uint32_t(i + 1), uint32_t(i + n + 1)});
        for (size_t i = 0; i + 1 < n; ++i)
            tris.push_back({uint32_t(i), uint32_t(i + n + 1), uint32_t(i + n)});
        add(pts, nrms, tris, isWorn, customUv, face);
    }

    void plane(const Vec3& center, int face, int side, const Vec3& extent) {
        int u = 0, v = 1;
        if (face == 0) { u = 2; v = 1; }
        else if (face == 1) { u = 0; v = 2; }
        else { u = 0; v = 1; }
        const double sp = joinSpacing(size[u], size[v]);
        const int nu = std::max(1, int(std::ceil(extent[u] / sp)));
        const int nv = std::max(1, int(std::ceil(extent[v] / sp)));
        const Grid g = makeGrid(nu, nv);
        const size_t count = g.u.size();
        std::vector<Vec3> pts(count);
        for (size_t i = 0; i < count; ++i) {
            pts[i][face] = center[face];
            pts[i][u] = center[u] + extent[u] * g.u[i];
            pts[i][v] = center[v] + extent[v] * g.v[i];
        }
        const std::vector<Vec3> nrms(count, axisVec(face, double(side)));
        std::vector<std::array<uint32_t, 3>> tris;
        tris.reserve(g.faces.size() / 3);
        for (size_t i = 0; i < g.faces.size(); i += 3)
            tris.push_back({g.faces[i], g.faces[i + 1], g.faces[i + 2]});
        add(pts, nrms, tris, false, nullptr, face);
    }
};

struct Bends {
    std::vector<Vec2> first, last;
    std::vector<double> length;
};

Bends computeBends(const std::vector<Vec2>& points, bool mouldingTurn) {
    const size_t n = points.size() - 1;
    std::vector<Vec2> normal(n);
    std::vector<double> length(n);
    for (size_t i = 0; i < n; ++i) {
        const double dx = points[i + 1][0] - points[i][0];
        const double dy = points[i + 1][1] - points[i][1];
        const double len = std::hypot(dx, dy);
        length[i] = len;
        if (mouldingTurn) normal[i] = {dy / len, -dx / len};
        else normal[i] = {dy / len, dx / len};
    }
    Bends b{normal, normal, std::move(length)};
    for (size_t i = 1; i < n; ++i) {
        const double dot = normal[i - 1][0] * normal[i][0] + normal[i - 1][1] * normal[i][1];
        if (dot > smoothCos) {
            const double mx = normal[i - 1][0] + normal[i][0];
            const double my = normal[i - 1][1] + normal[i][1];
            const double ml = std::hypot(mx, my);
            b.first[i] = b.last[i - 1] = {mx / ml, my / ml};
        }
    }
    return b;
}

bool buildMoulding(const Box& box, JoinBuilder& build) {
    const ProfileSpec& spec = box.profile;
    const Vec3& center = box.center;
    const Vec3& size = box.size;
    const int out = spec.out[0], outSign = spec.out[1];
    const int up = spec.up[0], upSign = spec.up[1];
    const int run = 3 - out - up;
    if (std::abs(size[out] - spec.of[out]) > epsJoinery ||
        std::abs(size[up] - spec.of[up]) > epsJoinery)
        return false;
    const bool fullRun = std::abs(size[run] - spec.of[run]) <= epsJoinery;
    const std::array<Vec2, 2> ends = fullRun ? spec.ends : std::array<Vec2, 2>{{{0.0, 0.0}, {0.0, 0.0}}};

    const auto curve = profileCurve(spec.name);
    std::vector<Vec2> points(curve.size());
    for (size_t i = 0; i < curve.size(); ++i)
        points[i] = {curve[i][0] * size[out], curve[i][1] * size[up]};
    const Bends bends = computeBends(points, true);
    const Vec2 section{size[out], size[up]};
    const double low = center[run] - size[run] / 2.0;
    const double high = center[run] + size[run] / 2.0;
    const int segs = std::max(1, int(std::ceil(size[run] / stepJoinery)));
    const size_t nSteps = size_t(segs) + 1;

    auto recess = [&](const Vec2& pt, const Vec2& end) {
        double sum = 0.0;
        for (int i = 0; i < 2; ++i)
            sum += (end[i] >= 0.0) ? end[i] * pt[i] : -end[i] * (section[i] - pt[i]);
        return sum;
    };
    auto makeRow = [&](const Vec2& pt) {
        std::vector<Vec3> rows(nSteps);
        const double po = center[out] + double(outSign) * (pt[0] - size[out] / 2.0);
        const double pu = center[up] + double(upSign) * (pt[1] - size[up] / 2.0);
        const double a = low + recess(pt, ends[0]);
        const double b = high - recess(pt, ends[1]);
        for (size_t k = 0; k < nSteps; ++k) {
            rows[k][out] = po;
            rows[k][up] = pu;
            rows[k][run] = a + (b - a) * linspaceVal(int(k), segs, 0.0, 1.0);
        }
        return rows;
    };
    auto worldNrm = [&](const Vec2& n) {
        return add3(axisVec(out, double(outSign) * n[0]), axisVec(up, double(upSign) * n[1]));
    };

    std::vector<double> arc(points.size(), 0.0);
    for (size_t i = 0; i < bends.length.size(); ++i) arc[i + 1] = arc[i] + bends.length[i];
    for (size_t i = 0; i < bends.length.size(); ++i) {
        const auto rowA = makeRow(points[i]);
        const auto rowB = makeRow(points[i + 1]);
        std::vector<Vec2> uv;
        uv.reserve(2 * nSteps);
        for (const Vec3& p : rowA) uv.push_back({p[run], arc[i]});
        for (const Vec3& p : rowB) uv.push_back({p[run], arc[i + 1]});
        build.strip(rowA, rowB, worldNrm(bends.first[i]), worldNrm(bends.last[i]),
                    bends.length[i] < arris, &uv, 0);
    }
    const std::array<std::tuple<Vec2, size_t, int>, 2> caps{{
        {ends[0], 0, -1},
        {ends[1], nSteps - 1, 1},
    }};
    for (const auto& [end, at, side] : caps) {
        if (end[0] != 0.0 || end[1] != 0.0) continue;
        for (size_t i = 0; i + 1 < points.size(); ++i) {
            const Vec2& a = points[i];
            const Vec2& b = points[i + 1];
            if (b[1] - a[1] > 1e-9) {
                const std::vector<Vec3> corners{
                    makeRow(a)[at],
                    makeRow(b)[at],
                    makeRow({0.0, b[1]})[at],
                    makeRow({0.0, a[1]})[at],
                };
                const std::vector<Vec3> nrms(4, axisVec(run, double(side)));
                build.add(corners, nrms, {{0, 1, 2}, {0, 2, 3}}, false, nullptr, run);
            }
        }
    }
    return true;
}

bool buildPanel(const Box& box, JoinBuilder& build) {
    const PanelSpec& spec = box.panel;
    const Vec3& center = box.center;
    const Vec3& size = box.size;
    for (int i = 0; i < 3; ++i) {
        if (std::abs(size[i] - spec.of[i]) > epsJoinery) return false;
    }
    const int out = spec.out[0], sign = spec.out[1];
    int u = -1, v = -1;
    for (int i = 0; i < 3; ++i) {
        if (i == out) continue;
        if (u < 0) u = i;
        else v = i;
    }
    const auto curve = panelCurve(spec.name);
    std::vector<Vec2> rings(curve.begin(), curve.end());
    const double scale = std::min(1.0, 0.45 * std::min(size[u], size[v]) / rings.back()[0]);
    double maxProj = 0.0;
    for (Vec2& r : rings) {
        r[0] *= scale;
        r[1] = std::min(r[1], size[out]);
        maxProj = std::max(maxProj, r[1]);
    }
    const Bends bends = computeBends(rings, false);
    const double crest = 0.6 * maxProj;
    const std::array<std::pair<int, int>, 2> pairs{{{u, v}, {v, u}}};
    for (const auto& [across, edge] : pairs) {
        const int segs = std::max(1, int(std::ceil(size[edge] / stepJoinery)));
        const size_t nSteps = size_t(segs) + 1;
        for (int side : {-1, 1}) {
            auto makeRow = [&](const Vec2& ring) {
                std::vector<Vec3> rows(nSteps);
                const double po = center[out] + double(sign) * (ring[1] - size[out] / 2.0);
                const double pa = center[across] + double(side) * (size[across] / 2.0 - ring[0]);
                const double halfEdge = size[edge] / 2.0 - ring[0];
                for (size_t k = 0; k < nSteps; ++k) {
                    rows[k][out] = po;
                    rows[k][across] = pa;
                    rows[k][edge] = center[edge] + linspaceVal(int(k), segs, -1.0, 1.0) * halfEdge;
                }
                return rows;
            };
            for (size_t i = 0; i < bends.length.size(); ++i) {
                const Vec3 n0 = add3(axisVec(across, double(side) * bends.first[i][0]),
                                     axisVec(out, double(sign) * bends.first[i][1]));
                const Vec3 n1 = add3(axisVec(across, double(side) * bends.last[i][0]),
                                     axisVec(out, double(sign) * bends.last[i][1]));
                const bool isWorn = (bends.length[i] < arris) &&
                                    (std::min(rings[i][1], rings[i + 1][1]) > crest);
                build.strip(makeRow(rings[i]), makeRow(rings[i + 1]), n0, n1, isWorn, nullptr, out);
            }
        }
    }
    Vec3 field = center;
    field[out] += double(sign) * (rings.back()[1] - size[out] / 2.0);
    const Vec3 extent{size[0] - 2.0 * rings.back()[0], size[1] - 2.0 * rings.back()[0],
                      size[2] - 2.0 * rings.back()[0]};
    build.plane(field, out, sign, extent);
    return true;
}

bool buildChamfer(const Box& box, JoinBuilder& build) {
    const Vec3& center = box.center;
    const Vec3& size = box.size;
    const double bevel = std::min(box.bevel, 0.35 * std::min({size[0], size[1], size[2]}));
    const Vec3 half{size[0] / 2.0, size[1] / 2.0, size[2] / 2.0};
    const Vec3 inner{size[0] - 2.0 * bevel, size[1] - 2.0 * bevel, size[2] - 2.0 * bevel};
    for (int axis = 0; axis < 3; ++axis) {
        for (int side : {-1, 1}) {
            Vec3 face = center;
            face[axis] += double(side) * half[axis];
            build.plane(face, axis, side, inner);
        }
    }
    for (int run = 0; run < 3; ++run) {
        int a = -1, b = -1;
        for (int i = 0; i < 3; ++i) {
            if (i == run) continue;
            if (a < 0) a = i;
            else b = i;
        }
        const int segs = std::max(1, int(std::ceil(inner[run] / stepJoinery)));
        const size_t nSteps = size_t(segs) + 1;
        for (int sa : {-1, 1}) {
            for (int sb : {-1, 1}) {
                std::vector<Vec3> r0(nSteps, center), r1(nSteps, center);
                for (size_t k = 0; k < nSteps; ++k) {
                    const double st = linspaceVal(int(k), segs, -0.5, 0.5) * inner[run];
                    r0[k][run] += st;
                    r1[k][run] += st;
                    r0[k][a] += double(sa) * half[a];
                    r0[k][b] += double(sb) * (half[b] - bevel);
                    r1[k][a] += double(sa) * (half[a] - bevel);
                    r1[k][b] += double(sb) * half[b];
                }
                build.strip(r0, r1, axisVec(a, double(sa)), axisVec(b, double(sb)), true, nullptr, a);
            }
        }
    }
    for (int sx = 0; sx < 2; ++sx) {
        for (int sy = 0; sy < 2; ++sy) {
            for (int sz = 0; sz < 2; ++sz) {
                const Vec3 s{2.0 * sx - 1.0, 2.0 * sy - 1.0, 2.0 * sz - 1.0};
                const Vec3 base{center[0] + s[0] * (half[0] - bevel),
                                center[1] + s[1] * (half[1] - bevel),
                                center[2] + s[2] * (half[2] - bevel)};
                const std::vector<Vec3> corners{
                    {base[0] + s[0] * bevel, base[1], base[2]},
                    {base[0], base[1] + s[1] * bevel, base[2]},
                    {base[0], base[1], base[2] + s[2] * bevel},
                };
                const std::vector<Vec3> nrms{
                    {s[0], 0.0, 0.0},
                    {0.0, s[1], 0.0},
                    {0.0, 0.0, s[2]},
                };
                build.add(corners, nrms, {{0, 1, 2}}, true, nullptr, 0);
            }
        }
    }
    return true;
}

uint32_t markDetailByte(uint8_t existing, uint8_t family) {
    const bool wooden = (family == 3 || family == 8 || family == 9);
    const uint32_t byte47 = uint32_t(family) + ((uint32_t(existing) & 16U) * (wooden ? 1U : 0U));
    return byte47 << 24;
}

void appendBoxMesh(const Box& box, const Material& mat,
                   std::vector<Vertex>& outVerts, std::vector<uint32_t>& outIndices) {
    const uint32_t vBase = uint32_t(outVerts.size());
    JoinBuilder builder(box.size, mat.pattern, box.grain);
    const bool shaped = (box.hasProfile && buildMoulding(box, builder)) ||
                        (box.hasPanel && buildPanel(box, builder)) ||
                        (box.bevel != 0.0 && buildChamfer(box, builder));
    if (shaped) {
        const JoinMesh mesh = builder.take();
        outVerts.reserve(outVerts.size() + mesh.points.size());
        for (size_t i = 0; i < mesh.points.size(); ++i) {
            const uint8_t wornByte = mesh.worn[i] ? 16U : 0U;
            outVerts.push_back({
                {float(mesh.points[i][0]), float(mesh.points[i][1]), float(mesh.points[i][2])},
                {float(mesh.normals[i][0]), float(mesh.normals[i][1]), float(mesh.normals[i][2])},
                {float(mesh.uv[i][0] / mat.meters), float(mesh.uv[i][1] / mat.meters)},
                float(mat.layer), 1.0f, 0.0f,
                markDetailByte(wornByte, mat.family), 0U, 0U, 0U,
            });
        }
        outIndices.reserve(outIndices.size() + mesh.indices.size());
        for (uint32_t idx : mesh.indices) outIndices.push_back(vBase + idx);
        return;
    }

    std::array<Grid, 6> grids;
    size_t addV = 0, addI = 0;
    for (size_t f = 0; f < 6; ++f) {
        const auto& fr = boxFrames[f];
        const double sp = joinSpacing(box.size[fr.u], box.size[fr.v]);
        const int nu = std::max(1, int(std::ceil(box.size[fr.u] / sp)));
        const int nv = std::max(1, int(std::ceil(box.size[fr.v] / sp)));
        grids[f] = makeGrid(nu, nv);
        addV += grids[f].u.size();
        addI += grids[f].faces.size();
    }
    const uint32_t day = markDetailByte(0, mat.family);
    outVerts.reserve(outVerts.size() + addV);
    outIndices.reserve(outIndices.size() + addI);
    uint32_t first = vBase;
    for (size_t f = 0; f < 6; ++f) {
        const auto& fr = boxFrames[f];
        const auto& g = grids[f];
        const bool swap = (mat.pattern == 1) && alongWood(box.size, fr.axis, box.grain);
        const double facePos = box.center[fr.axis] + double(fr.side) * 0.5 * box.size[fr.axis];
        for (size_t i = 0; i < g.u.size(); ++i) {
            const double alongU = box.center[fr.u] + double(fr.uSign) * box.size[fr.u] * g.u[i];
            const double alongV = box.center[fr.v] + double(fr.vSign) * box.size[fr.v] * g.v[i];
            Vec3 pos{};
            pos[fr.axis] = facePos;
            pos[fr.u] = alongU;
            pos[fr.v] = alongV;
            Vec3 nrm{};
            nrm[fr.axis] = double(fr.side);
            double tu, tv;
            if (mat.pattern == 2) {
                tu = 0.5 - g.u[i];
                tv = 0.5 + g.v[i];
            } else {
                const double cu = alongU * double(fr.uSign) / mat.meters;
                const double cv = alongV * double(fr.vSign) / mat.meters;
                tu = swap ? cv : cu;
                tv = swap ? cu : cv;
            }
            outVerts.push_back({
                {float(pos[0]), float(pos[1]), float(pos[2])},
                {float(nrm[0]), float(nrm[1]), float(nrm[2])},
                {float(tu), float(tv)},
                float(mat.layer), 1.0f, 0.0f,
                day, 0U, 0U, 0U,
            });
        }
        for (uint32_t idx : g.faces) outIndices.push_back(first + idx);
        first += uint32_t(g.u.size());
    }
}

// --- Carga / Validação ---

void checkFormatError(const std::filesystem::path& path, std::string_view reason) {
    throw std::runtime_error(path.string() + ": " + std::string(reason) + ". " + std::string(prepareHint));
}

void verifyPackage(const std::filesystem::path& packagePath, uint64_t expectedSize,
                   const std::string& expectedDigest) {
    std::ifstream in(packagePath, std::ios::binary | std::ios::ate);
    if (!in)
        throw std::runtime_error("casa.estrutura não pode ser verificado: pacote ausente (" +
                                 packagePath.string() + "). " + std::string(prepareHint));
    const auto endPos = in.tellg();
    if (endPos < 0)
        throw std::runtime_error("casa.estrutura não pode ser verificado: falha ao ler " +
                                 packagePath.string() + ". " + std::string(prepareHint));
    const uint64_t actualSize = uint64_t(endPos);
    in.seekg(0, std::ios::beg);
    const size_t headSize = size_t(std::min<uint64_t>(actualSize, packageHeadBytes));
    std::vector<uint8_t> head(headSize);
    if (headSize > 0 && !in.read(reinterpret_cast<char*>(head.data()), std::streamsize(headSize)))
        throw std::runtime_error("casa.estrutura não pode ser verificado: leitura incompleta de " +
                                 packagePath.string() + ". " + std::string(prepareHint));
    const std::string actualDigest = packageDigest(actualSize, head);
    if (actualSize != expectedSize || actualDigest != expectedDigest)
        throw std::runtime_error("casa.estrutura não pertence a este casa.vig. " + std::string(prepareHint));
}

} // namespace

struct Demolition::Impl {
    std::vector<Material> materials;
    std::vector<HouseBase> baseHouses;
    std::vector<std::vector<StaticEntry>> staticGroups;
    std::unordered_map<StaticKey, size_t, StaticKeyHash> staticLookup;

    std::vector<HouseState> previousPlans;
    std::vector<Impact> previousImpacts;
    std::vector<size_t> previousDebris; // Caixas soltas por golpe.
    std::vector<size_t> previousPieces; // Peças soltas por golpe.

    std::optional<std::pair<size_t, Hit>> findImpact(const Impact& item) const {
        const Vec3 local{double(item.point.x), double(item.point.y), double(item.point.z)};
        const double radius = double(item.centimeters) / 100.0;
        const std::array<int, 3> allAxes{0, 1, 2};
        for (size_t h = 0; h < baseHouses.size(); ++h) {
            const HouseBase& house = baseHouses[h];
            for (size_t e = 0; e < house.entities.size(); ++e) {
                const EntityDef& ent = house.entities[e];
                if (ent.kind != Kind::Floor && ent.kind != Kind::Wall) continue;
                double height = local[1] - 3.0 * ent.floor;
                int32_t side = 1;
                if (ent.kind == Kind::Floor) {
                    if (!(-ent.thickness <= height && height <= 0.0)) continue;
                    height = 0.0;
                    side = 1;
                } else {
                    const int normal = wallNormal(ent);
                    side = (local[normal] >= ent.a[normal / 2]) ? 1 : -1;
                }
                for (size_t bIdx : house.entityBoxes[e]) {
                    const Box& box = house.boxes[bIdx];
                    if (ent.kind == Kind::Wall && !box.wallCore) continue;
                    if (pointInside(local, boxBounds(box), allAxes)) {
                        Hit hit{int32_t(e), local[0], local[2], height, int32_t(item.pd), radius, side};
                        return std::make_pair(h, hit);
                    }
                }
            }
        }
        return std::nullopt;
    }
};

Demolition::Demolition(std::unique_ptr<Impl> p) : impl(std::move(p)) {}
Demolition::~Demolition() = default;
Demolition::Demolition(Demolition&&) noexcept = default;
Demolition& Demolition::operator=(Demolition&&) noexcept = default;

Demolition Demolition::load(const std::filesystem::path& structurePath,
                            const std::filesystem::path& packagePath) {
    std::ifstream in(structurePath, std::ios::binary);
    if (!in) checkFormatError(structurePath, "arquivo casa.estrutura ausente ou ilegível");
    Json doc;
    try {
        in >> doc;
    } catch (const std::exception& exc) {
        checkFormatError(structurePath, std::string("JSON inválido em casa.estrutura: ") + exc.what());
    }
    if (!doc.is_object()) checkFormatError(structurePath, "formato raiz inválido");
    if (!doc.contains("magic") || !doc["magic"].is_string() || doc["magic"].get<std::string>() != "EST1")
        checkFormatError(structurePath, "assinatura inválida (esperado EST1)");
    if (!doc.contains("version") || !doc["version"].is_number_integer() || doc["version"].get<int>() != 1)
        checkFormatError(structurePath, "versão incompatível de casa.estrutura");
    for (const char* req : {"package_bytes", "package_digest", "materials", "houses", "static"}) {
        if (!doc.contains(req)) checkFormatError(structurePath, std::string("campo obrigatório ausente: ") + req);
    }
    if (!packagePath.empty()) {
        verifyPackage(packagePath, doc.at("package_bytes").get<uint64_t>(),
                      doc.at("package_digest").get<std::string>());
    }

    auto state = std::make_unique<Impl>();
    try {
        for (const auto& m : doc.at("materials")) {
            Material mat;
            mat.name = m.at("name").get<std::string>();
            mat.layer = m.at("layer").get<int32_t>();
            mat.meters = m.at("meters").get<double>();
            mat.family = uint8_t(m.at("family").get<int>());
            mat.pattern = uint8_t(m.at("pattern").get<int>());
            state->materials.push_back(std::move(mat));
        }
        for (const auto& h : doc.at("houses")) {
            HouseBase house;
            house.id = h.at("id").get<std::string>();
            house.foundation = h.at("foundation").get<int32_t>();
            for (const auto& b : h.at("boxes")) {
                Box box;
                box.center = b.at("c").get<Vec3>();
                box.size = b.at("s").get<Vec3>();
                box.mat = b.at("m").get<uint32_t>();
                box.solid = b.value("solid", false);
                box.wallCore = b.value("core", false);
                box.motion = b.value("motion", false);
                if (b.contains("grain")) box.grain = int8_t(b.at("grain").get<int>());
                box.bevel = b.value("bevel", 0.0);
                if (b.contains("profile")) {
                    const auto& p = b.at("profile");
                    box.hasProfile = true;
                    box.profile.name = uint8_t(p.at("name").get<int>());
                    box.profile.out = p.at("out").get<std::array<int, 2>>();
                    box.profile.up = p.at("up").get<std::array<int, 2>>();
                    box.profile.ends = p.at("ends").get<std::array<Vec2, 2>>();
                    box.profile.of = p.at("of").get<Vec3>();
                }
                if (b.contains("panel")) {
                    const auto& p = b.at("panel");
                    box.hasPanel = true;
                    box.panel.name = uint8_t(p.at("name").get<int>());
                    box.panel.out = p.at("out").get<std::array<int, 2>>();
                    box.panel.of = p.at("of").get<Vec3>();
                }
                house.boxes.push_back(box);
            }
            for (const auto& e : h.at("entities")) {
                EntityDef ent;
                ent.id = e.at("id").get<std::string>();
                ent.kind = parseKind(e.at("kind").get<std::string>());
                house.entityBoxes.push_back(e.at("boxes").get<std::vector<size_t>>());
                if (e.contains("supports")) ent.supports = e.at("supports").get<std::vector<int32_t>>();
                if (e.contains("mount")) ent.mount = e.at("mount").get<int32_t>();
                if (e.contains("core")) ent.core = Core(e.at("core").get<int>());
                if (e.contains("floor")) ent.floor = e.at("floor").get<int32_t>();
                if (e.contains("thickness")) ent.thickness = e.at("thickness").get<double>();
                if (ent.kind == Kind::Wall) {
                    ent.a = e.at("a").get<Vec2>();
                    ent.b = e.at("b").get<Vec2>();
                }
                if (ent.kind == Kind::Window) {
                    const auto& op = e.at("opening");
                    ent.opening.center = op.at("c").get<Vec3>();
                    ent.opening.size = op.at("s").get<Vec3>();
                }
                if (ent.kind == Kind::Stairs) {
                    ent.rect = e.at("rect").get<std::array<double, 4>>();
                    ent.feet = e.at("feet").get<double>();
                }
                house.entities.push_back(std::move(ent));
            }
            for (const auto& p : h.at("panes")) {
                house.panes.push_back({p.at(0).get<Vec3>(), p.at(1).get<Vec3>(), p.at(2).get<Vec3>()});
            }
            state->baseHouses.push_back(std::move(house));
        }
        for (const auto& s : doc.at("static")) {
            const size_t hIdx = s.at(0).get<size_t>();
            const size_t bIdx = s.at(1).get<size_t>();
            const uint32_t batch = s.at(2).get<uint32_t>();
            const int32_t body = s.at(3).get<int32_t>();
            const StaticKey key = makeStaticKey(state->baseHouses.at(hIdx).boxes.at(bIdx));
            auto [it, inserted] = state->staticLookup.emplace(key, state->staticGroups.size());
            if (inserted) state->staticGroups.emplace_back();
            state->staticGroups[it->second].push_back({batch, body});
        }
    } catch (const std::exception& exc) {
        checkFormatError(structurePath, std::string("estrutura inválida: ") + exc.what());
    }

    state->previousPlans.reserve(state->baseHouses.size());
    for (const auto& h : state->baseHouses) state->previousPlans.push_back(makeFreshState(h));
    return Demolition(std::move(state));
}

bool Demolition::embed(glm::vec3& point, float reach) const {
    constexpr double inset = 1e-3; // Dentro, mesmo com o arredondamento para float.
    const Vec3 from{double(point.x), double(point.y), double(point.z)};
    double nearest = double(reach) * double(reach);
    bool found = false;
    for (const HouseBase& house : impl->baseHouses) {
        for (size_t e = 0; e < house.entities.size(); ++e) {
            const EntityDef& ent = house.entities[e];
            if (ent.kind != Kind::Floor && ent.kind != Kind::Wall) continue;
            for (size_t b : house.entityBoxes[e]) {
                const Box& box = house.boxes[b];
                if (ent.kind == Kind::Wall && !box.wallCore) continue;
                Span bounds = boxBounds(box);
                if (ent.kind == Kind::Floor) { // A mesma faixa de altura que findImpact aceita.
                    const double top = 3.0 * ent.floor;
                    bounds[1] = {std::max(bounds[1][0], top - ent.thickness), std::min(bounds[1][1], top)};
                }
                Vec3 inside{};
                double away = 0;
                for (int i = 0; i < 3; ++i) {
                    const double margin = std::min(inset, (bounds[i][1] - bounds[i][0]) * 0.5);
                    if (margin < 0) { away = inf; break; }
                    inside[i] = std::clamp(from[i], bounds[i][0] + margin, bounds[i][1] - margin);
                    away += (inside[i] - from[i]) * (inside[i] - from[i]);
                }
                if (away > nearest) continue;
                nearest = away;
                found = true;
                point = {float(inside[0]), float(inside[1]), float(inside[2])};
            }
        }
    }
    return found;
}

Demolition::Result Demolition::rebuild(std::span<const Impact> impacts, size_t applied, uint32_t reserved) {
    const auto start = std::chrono::steady_clock::now();
    if (applied > impacts.size())
        throw std::invalid_argument("Histórico de impactos inválido");

    auto& s = *impl;
    const size_t prefix = (applied > 0 && s.previousImpacts.size() == applied &&
                           std::equal(s.previousImpacts.begin(), s.previousImpacts.end(), impacts.begin()))
                              ? applied
                              : 0;
    std::vector<HouseState> plans;
    if (prefix > 0) {
        plans = s.previousPlans;
    } else {
        plans.reserve(s.baseHouses.size());
        for (const auto& h : s.baseHouses) plans.push_back(makeFreshState(h));
    }

    std::vector<std::vector<Hit>> hits(s.baseHouses.size());
    std::vector<size_t> debris(s.previousDebris.begin(), s.previousDebris.begin() + prefix);
    std::vector<size_t> loosened(s.previousPieces.begin(), s.previousPieces.begin() + prefix);
    size_t debrisSum = std::reduce(debris.begin(), debris.end());
    size_t pieceSum = std::reduce(loosened.begin(), loosened.end());

    Result result;
    int64_t shots = 0;
    for (size_t i = 0; i < impacts.size(); ++i) {
        const Impact& item = impacts[i];
        shots += (item.creature == 0) ? 1 : 0;
        const auto found = s.findImpact(item);
        if (!found) {
            if (item.creature != 0) result.inert.push_back(uint32_t(i));
            else if (i >= prefix) {
                debris.push_back(0);
                loosened.push_back(0);
            }
            continue;
        }
        const auto [hIdx, hit] = *found;
        hits[hIdx].push_back(hit);
        if (i < prefix) continue;

        const HouseBase& base = s.baseHouses[hIdx];
        const HouseState& before = plans[hIdx];
        HouseState after = damageApply(base, hits[hIdx]);
        const bool useless = isUseless(after.damageHits.back().result);
        std::vector<Fragment> pieces;
        if (!(item.creature != 0 && useless))
            pieces = fractureHouse(base, before, after, s.materials);
        size_t loose = 0;
        for (const auto& f : pieces) loose += f.boxes.size();
        const int64_t needed = int64_t(debrisSum) + int64_t(loose) +
                               int64_t(defaultShotReserve) * (int64_t(reserved) - shots);
        if (item.creature != 0 && (useless || needed > int64_t(defaultDebrisBoxes) ||
                                   pieceSum + pieces.size() > Rubble::maxFragments)) {
            hits[hIdx].pop_back();
            result.inert.push_back(uint32_t(i));
            continue;
        }
        debris.push_back(loose);
        debrisSum += loose;
        loosened.push_back(pieces.size());
        pieceSum += pieces.size();
        for (size_t p = 0; p < after.paneAlive.size(); ++p) after.paneAlive[p] &= before.paneAlive[p];
        plans[hIdx] = std::move(after);
        if (i >= applied) {
            result.fragments.insert(result.fragments.end(),
                                    std::make_move_iterator(pieces.begin()),
                                    std::make_move_iterator(pieces.end()));
        }
    }

    if (!result.inert.empty() && applied + result.inert.size() == impacts.size()) {
        result.changed = false;
        result.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        return result;
    }

    std::vector<uint8_t> isInert(impacts.size(), 0);
    for (uint32_t idx : result.inert) isInert[idx] = 1;
    std::vector<Impact> keptImpacts;
    keptImpacts.reserve(impacts.size() - result.inert.size());
    for (size_t i = 0; i < impacts.size(); ++i) {
        if (!isInert[i]) keptImpacts.push_back(impacts[i]);
    }

    std::vector<size_t> remainingCount(s.staticGroups.size());
    for (size_t g = 0; g < s.staticGroups.size(); ++g) remainingCount[g] = s.staticGroups[g].size();

    for (const auto& plan : plans) {
        for (const Box& box : plan.boxes) {
            if (box.motion) continue;
            const auto it = s.staticLookup.find(makeStaticKey(box));
            if (it != s.staticLookup.end() && remainingCount[it->second] > 0) {
                --remainingCount[it->second];
                continue;
            }
            const Material& mat = s.materials[box.mat];
            appendBoxMesh(box, mat, result.vertices, result.indices);
            if (box.solid) {
                result.bodies.push_back({
                    glm::vec3(float(box.center[0]), float(box.center[1]), float(box.center[2])),
                    glm::vec3(float(box.size[0]), float(box.size[1]), float(box.size[2])),
                });
                result.layers.push_back(uint32_t(mat.layer));
            }
        }
    }

    for (size_t g = 0; g < s.staticGroups.size(); ++g) {
        const auto& grp = s.staticGroups[g];
        for (size_t k = 0; k < remainingCount[g]; ++k) {
            result.hidden.push_back(grp[k].batch);
            if (grp[k].body >= 0) result.removed.push_back(uint32_t(grp[k].body));
        }
    }

    uint32_t globalPane = 0;
    for (const auto& plan : plans) {
        for (uint8_t alive : plan.paneAlive) {
            if (!alive) result.brokenPanes.push_back(globalPane);
            ++globalPane;
        }
    }

    for (size_t h = 0; h < s.baseHouses.size(); ++h) {
        const HouseBase& base = s.baseHouses[h];
        const HouseState& plan = plans[h];
        for (size_t e = 0; e < base.entities.size(); ++e) {
            if (!plan.entityAlive[e]) continue;
            const EntityDef& ent = base.entities[e];
            if (ent.kind == Kind::Floor || ent.kind == Kind::Ceiling) {
                for (size_t bIdx : plan.entityBoxes[e]) {
                    const Span sp = boxBounds(plan.boxes[bIdx]);
                    result.slabs.push_back({
                        float(sp[0][0]), float(sp[2][0]), float(sp[0][1]), float(sp[2][1]),
                        float(sp[1][0]), float(sp[1][1]),
                    });
                }
            } else if (ent.kind == Kind::Stairs) {
                result.flights.push_back({
                    float(ent.rect[0]), float(ent.rect[1]), float(ent.rect[2]), float(ent.rect[3]),
                    float(ent.feet),
                });
            }
        }
    }

    s.previousPlans = std::move(plans);
    s.previousImpacts = std::move(keptImpacts);
    s.previousDebris = std::move(debris);
    s.previousPieces = std::move(loosened);

    result.changed = true;
    result.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    return result;
}

} // namespace venn
