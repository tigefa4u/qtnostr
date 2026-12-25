#include "nostr_crypto.h"

#include <QCryptographicHash>
#include <QMessageAuthenticationCode>
#include <QRandomGenerator>
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <memory>

#include <openssl/crypto.h>
#include <openssl/evp.h>

namespace nostr {
namespace {

using u64 = uint64_t;
using u128 = unsigned __int128;

struct U256 {
    u64 w[4] = {0, 0, 0, 0};
};

struct U512 {
    u64 w[8] = {0, 0, 0, 0, 0, 0, 0, 0};
};

constexpr U256 P{{0xFFFFFFFEFFFFFC2FULL, 0xFFFFFFFFFFFFFFFFULL, 0xFFFFFFFFFFFFFFFFULL,
                  0xFFFFFFFFFFFFFFFFULL}};
constexpr U256 N{{0xBFD25E8CD0364141ULL, 0xBAAEDCE6AF48A03BULL, 0xFFFFFFFFFFFFFFFEULL,
                  0xFFFFFFFFFFFFFFFFULL}};
constexpr U256 GX{{0x59F2815B16F81798ULL, 0x029BFCDB2DCE28D9ULL, 0x55A06295CE870B07ULL,
                   0x79BE667EF9DCBBACULL}};
constexpr U256 GY{{0x9C47D08FFB10D4B8ULL, 0xFD17B448A6855419ULL, 0x5DA4FBFC0E1108A8ULL,
                   0x483ADA7726A3C465ULL}};

bool isZero(const U256 &a) { return (a.w[0] | a.w[1] | a.w[2] | a.w[3]) == 0; }

int cmp(const U256 &a, const U256 &b) {
    for (int i = 3; i >= 0; --i) {
        if (a.w[i] != b.w[i])
            return a.w[i] < b.w[i] ? -1 : 1;
    }
    return 0;
}

bool equal(const U256 &a, const U256 &b) { return cmp(a, b) == 0; }

U256 fromBytes(const QByteArray &bytes) {
    U256 r;
    if (bytes.size() != 32)
        return r;
    for (int i = 0; i < 4; ++i) {
        u64 v = 0;
        const int offset = (3 - i) * 8;
        for (int j = 0; j < 8; ++j)
            v = (v << 8) | static_cast<u64>(static_cast<unsigned char>(bytes[offset + j]));
        r.w[i] = v;
    }
    return r;
}

QByteArray toBytes(const U256 &a) {
    QByteArray out(32, '\0');
    for (int i = 0; i < 4; ++i) {
        const int offset = (3 - i) * 8;
        for (int j = 0; j < 8; ++j)
            out[offset + j] = static_cast<char>((a.w[i] >> (8 * (7 - j))) & 0xFF);
    }
    return out;
}

U256 addRaw(const U256 &a, const U256 &b, u64 *carryOut = nullptr) {
    U256 r;
    u128 carry = 0;
    for (int i = 0; i < 4; ++i) {
        const u128 sum = static_cast<u128>(a.w[i]) + b.w[i] + carry;
        r.w[i] = static_cast<u64>(sum);
        carry = sum >> 64;
    }
    if (carryOut)
        *carryOut = static_cast<u64>(carry);
    return r;
}

U256 subRaw(const U256 &a, const U256 &b, u64 *borrowOut = nullptr) {
    U256 r;
    u64 borrow = 0;
    for (int i = 0; i < 4; ++i) {
        const u128 ai = a.w[i];
        const u128 bi = static_cast<u128>(b.w[i]) + borrow;
        r.w[i] = static_cast<u64>(ai - bi);
        borrow = ai < bi ? 1 : 0;
    }
    if (borrowOut)
        *borrowOut = borrow;
    return r;
}

U512 mulFull(const U256 &a, const U256 &b) {
    U512 r;
    for (int i = 0; i < 4; ++i) {
        u128 carry = 0;
        for (int j = 0; j < 4; ++j) {
            const u128 cur = static_cast<u128>(a.w[i]) * b.w[j] + r.w[i + j] + carry;
            r.w[i + j] = static_cast<u64>(cur);
            carry = cur >> 64;
        }
        int k = i + 4;
        while (carry && k < 8) {
            const u128 cur = static_cast<u128>(r.w[k]) + carry;
            r.w[k] = static_cast<u64>(cur);
            carry = cur >> 64;
            ++k;
        }
    }
    return r;
}

// p = 2^256 - 2^32 - 977, so 2^256 folds back as 2^32 + 977.
constexpr u64 kFold = 0x1000003D1ULL;

U256 reduceP(const U512 &x) {
    u64 v[8];
    for (int i = 0; i < 8; ++i)
        v[i] = x.w[i];
    for (int round = 0; round < 8 && (v[4] | v[5] | v[6] | v[7]); ++round) {
        u64 hi[4] = {v[4], v[5], v[6], v[7]};
        u64 tmp[5] = {0, 0, 0, 0, 0};
        u128 carry = 0;
        for (int i = 0; i < 4; ++i) {
            const u128 prod = static_cast<u128>(hi[i]) * kFold + carry;
            tmp[i] = static_cast<u64>(prod);
            carry = prod >> 64;
        }
        tmp[4] = static_cast<u64>(carry);
        u64 addCarry = 0;
        for (int i = 0; i < 4; ++i) {
            const u128 sum = static_cast<u128>(v[i]) + tmp[i] + addCarry;
            v[i] = static_cast<u64>(sum);
            addCarry = static_cast<u64>(sum >> 64);
        }
        v[4] = tmp[4] + addCarry;
        v[5] = v[6] = v[7] = 0;
    }
    U256 r{{v[0], v[1], v[2], v[3]}};
    if (cmp(r, P) >= 0)
        r = subRaw(r, P);
    return r;
}

U256 fadd(const U256 &a, const U256 &b) {
    u64 carry = 0;
    U256 r = addRaw(a, b, &carry);
    if (carry || cmp(r, P) >= 0)
        r = subRaw(r, P);
    return r;
}

U256 fsub(const U256 &a, const U256 &b) {
    if (cmp(a, b) >= 0)
        return subRaw(a, b);
    U256 r = subRaw(a, b);
    return addRaw(r, P);
}

U256 fneg(const U256 &a) { return isZero(a) ? U256{} : subRaw(P, a); }

U256 fmul(const U256 &a, const U256 &b) { return reduceP(mulFull(a, b)); }

U256 fsqr(const U256 &a) { return fmul(a, a); }

U256 fpow(U256 base, const U256 &exp) {
    U256 result{{1, 0, 0, 0}};
    for (int bit = 255; bit >= 0; --bit) {
        result = fsqr(result);
        if ((exp.w[bit / 64] >> (bit % 64)) & 1)
            result = fmul(result, base);
    }
    return result;
}

U256 finv(const U256 &a) {
    const U256 exp = subRaw(P, U256{{2, 0, 0, 0}});
    return fpow(a, exp);
}

U256 shiftRight(const U256 &a, int bits) {
    U256 r;
    for (int i = 0; i < 4; ++i) {
        const int src = i + bits / 64;
        const int rem = bits % 64;
        u64 v = src < 4 ? a.w[src] >> rem : 0;
        if (rem && src + 1 < 4)
            v |= a.w[src + 1] << (64 - rem);
        r.w[i] = v;
    }
    return r;
}

// Montgomery arithmetic modulo the curve order n.
struct Mont {
    U256 n = N;
    u64 n0inv = 0;
    U256 r2;

    Mont() {
        u64 inv = 1;
        for (int i = 0; i < 6; ++i)
            inv *= 2 - n.w[0] * inv;
        n0inv = 0 - inv;

        U256 r{{1, 0, 0, 0}};
        for (int i = 0; i < 256; ++i)
            r = addMod(r, r);
        for (int i = 0; i < 256; ++i)
            r = addMod(r, r);
        r2 = r;
    }

    U256 addMod(const U256 &a, const U256 &b) const {
        u64 carry = 0;
        U256 r = addRaw(a, b, &carry);
        if (carry || cmp(r, n) >= 0)
            r = subRaw(r, n);
        return r;
    }

    U256 subMod(const U256 &a, const U256 &b) const {
        if (cmp(a, b) >= 0)
            return subRaw(a, b);
        return addRaw(subRaw(a, b), n);
    }

    U256 montMul(const U256 &a, const U256 &b) const {
        u64 t[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0};
        for (int i = 0; i < 4; ++i) {
            u128 carry = 0;
            for (int j = 0; j < 4; ++j) {
                const u128 cur = static_cast<u128>(a.w[i]) * b.w[j] + t[i + j] + carry;
                t[i + j] = static_cast<u64>(cur);
                carry = cur >> 64;
            }
            int k = i + 4;
            while (carry && k < 9) {
                const u128 cur = static_cast<u128>(t[k]) + carry;
                t[k] = static_cast<u64>(cur);
                carry = cur >> 64;
                ++k;
            }
        }
        for (int i = 0; i < 4; ++i) {
            const u64 m = t[i] * n0inv;
            u128 carry = 0;
            for (int j = 0; j < 4; ++j) {
                const u128 cur = static_cast<u128>(t[i + j]) + static_cast<u128>(m) * n.w[j] + carry;
                t[i + j] = static_cast<u64>(cur);
                carry = cur >> 64;
            }
            int k = i + 4;
            while (carry && k < 9) {
                const u128 cur = static_cast<u128>(t[k]) + carry;
                t[k] = static_cast<u64>(cur);
                carry = cur >> 64;
                ++k;
            }
        }
        U256 r{{t[4], t[5], t[6], t[7]}};
        if (t[8] || cmp(r, n) >= 0)
            r = subRaw(r, n);
        return r;
    }

    U256 toMont(const U256 &a) const { return montMul(a, r2); }
    U256 fromMont(const U256 &a) const { return montMul(a, U256{{1, 0, 0, 0}}); }
    U256 mulMod(const U256 &a, const U256 &b) const { return montMul(toMont(a), b); }

    U256 powMod(U256 base, const U256 &exp) const {
        U256 result{{1, 0, 0, 0}};
        for (int bit = 255; bit >= 0; --bit) {
            result = mulMod(result, result);
            if ((exp.w[bit / 64] >> (bit % 64)) & 1)
                result = mulMod(result, base);
        }
        return result;
    }

    U256 invMod(const U256 &a) const {
        const U256 exp = subRaw(n, U256{{2, 0, 0, 0}});
        return powMod(a, exp);
    }
};

const Mont &mont() {
    static const Mont ctx;
    return ctx;
}

struct Point {
    U256 x, y, z;
    bool inf = true;
};

Point infinity() { return Point{}; }

Point pointFromAffine(const U256 &x, const U256 &y) {
    Point p;
    p.x = x;
    p.y = y;
    p.z = U256{{1, 0, 0, 0}};
    p.inf = false;
    return p;
}

Point pointDouble(const Point &p) {
    if (p.inf || isZero(p.y))
        return infinity();
    const U256 a = fsqr(p.x);
    const U256 b = fsqr(p.y);
    const U256 c = fsqr(b);
    const U256 xb = fadd(p.x, b);
    const U256 t = fsqr(xb);
    const U256 inner = fsub(fsub(t, a), c);
    const U256 d = fadd(inner, inner);
    const U256 e = fadd(a, fadd(a, a));
    const U256 f = fsqr(e);
    const U256 x3 = fsub(f, fadd(d, d));
    U256 c8 = c;
    c8 = fadd(c8, c8);
    c8 = fadd(c8, c8);
    c8 = fadd(c8, c8);
    const U256 y3 = fsub(fmul(e, fsub(d, x3)), c8);
    const U256 yz = fmul(p.y, p.z);
    const U256 z3 = fadd(yz, yz);
    return Point{x3, y3, z3, false};
}

Point pointAdd(const Point &p, const Point &q) {
    if (p.inf)
        return q;
    if (q.inf)
        return p;
    const U256 z1z1 = fsqr(p.z);
    const U256 z2z2 = fsqr(q.z);
    const U256 u1 = fmul(p.x, z2z2);
    const U256 u2 = fmul(q.x, z1z1);
    const U256 s1 = fmul(p.y, fmul(q.z, z2z2));
    const U256 s2 = fmul(q.y, fmul(p.z, z1z1));
    const U256 h = fsub(u2, u1);
    const U256 rr = fsub(s2, s1);
    if (isZero(h)) {
        if (isZero(rr))
            return pointDouble(p);
        return infinity();
    }
    const U256 hh = fsqr(h);
    const U256 hhh = fmul(h, hh);
    const U256 v = fmul(u1, hh);
    const U256 x3 = fsub(fsub(fsqr(rr), hhh), fadd(v, v));
    const U256 y3 = fsub(fmul(rr, fsub(v, x3)), fmul(s1, hhh));
    const U256 z3 = fmul(fmul(p.z, q.z), h);
    return Point{x3, y3, z3, false};
}

Point pointNegate(const Point &p) {
    if (p.inf)
        return p;
    return Point{p.x, fneg(p.y), p.z, false};
}

Point scalarMult(const U256 &k, const Point &base) {
    Point result = infinity();
    for (int bit = 255; bit >= 0; --bit) {
        result = pointDouble(result);
        if ((k.w[bit / 64] >> (bit % 64)) & 1)
            result = pointAdd(result, base);
    }
    return result;
}

struct Affine {
    U256 x, y;
    bool inf = true;
};

Affine toAffine(const Point &p) {
    if (p.inf || isZero(p.z))
        return {};
    const U256 zinv = finv(p.z);
    const U256 z2 = fsqr(zinv);
    const U256 z3 = fmul(z2, zinv);
    return Affine{fmul(p.x, z2), fmul(p.y, z3), false};
}

Point generator() { return pointFromAffine(GX, GY); }

QByteArray taggedHash(const char *tag, const QByteArray &msg) {
    const QByteArray tagHash = QCryptographicHash::hash(QByteArray(tag), QCryptographicHash::Sha256);
    return QCryptographicHash::hash(tagHash + tagHash + msg, QCryptographicHash::Sha256);
}

bool liftX(const U256 &x, Point *out) {
    if (cmp(x, P) >= 0)
        return false;
    const U256 seven{{7, 0, 0, 0}};
    const U256 c = fadd(fmul(fsqr(x), x), seven);
    U256 exp = addRaw(P, U256{{1, 0, 0, 0}});
    exp = shiftRight(exp, 2);
    U256 y = fpow(c, exp);
    if (!equal(fsqr(y), c))
        return false;
    if (y.w[0] & 1)
        y = fneg(y);
    *out = pointFromAffine(x, y);
    return true;
}

QByteArray randomBytes(int count) {
    QByteArray out(count, '\0');
    // QRandomGenerator::system() is the OS-backed generator, for key material.
    QRandomGenerator::system()->generate(reinterpret_cast<quint32 *>(out.data()),
                                         reinterpret_cast<quint32 *>(out.data() + (count & ~3)));
    if (count & 3) {
        const quint32 tail = QRandomGenerator::system()->generate();
        std::memcpy(out.data() + (count & ~3), &tail, count & 3);
    }
    return out;
}

// --- bech32 ---------------------------------------------------------------

const char *kBech32Charset = "qpzry9x8gf2tvdw0s3jn54khce6mua7l";

quint32 polymod(const QVector<int> &values) {
    static const quint32 gen[5] = {0x3b6a57b2, 0x26508e6d, 0x1ea119fa, 0x3d4233dd, 0x2a1462b3};
    quint32 chk = 1;
    for (int v : values) {
        const quint32 b = chk >> 25;
        chk = ((chk & 0x1ffffff) << 5) ^ static_cast<quint32>(v);
        for (int i = 0; i < 5; ++i)
            if ((b >> i) & 1)
                chk ^= gen[i];
    }
    return chk;
}

QVector<int> hrpExpand(const QString &hrp) {
    QVector<int> out;
    out.reserve(hrp.size() * 2 + 1);
    for (const QChar c : hrp)
        out.append(c.unicode() >> 5);
    out.append(0);
    for (const QChar c : hrp)
        out.append(c.unicode() & 31);
    return out;
}

bool convertBits(const QByteArray &in, int fromBits, int toBits, bool pad, QVector<int> *out) {
    out->clear();
    int acc = 0;
    int bits = 0;
    const int maxv = (1 << toBits) - 1;
    for (const char ch : in) {
        const int value = static_cast<unsigned char>(ch);
        if (value >> fromBits)
            return false;
        acc = (acc << fromBits) | value;
        bits += fromBits;
        while (bits >= toBits) {
            bits -= toBits;
            out->append((acc >> bits) & maxv);
        }
    }
    if (pad) {
        if (bits)
            out->append((acc << (toBits - bits)) & maxv);
    } else if (bits >= fromBits || ((acc << (toBits - bits)) & maxv)) {
        return false;
    }
    return true;
}

bool convert5To8(const QVector<int> &values, QByteArray *out) {
    out->clear();
    int acc = 0;
    int bits = 0;
    for (int v : values) {
        if (v < 0 || v >= 32)
            return false;
        acc = (acc << 5) | v;
        bits += 5;
        while (bits >= 8) {
            bits -= 8;
            out->append(static_cast<char>((acc >> bits) & 0xFF));
        }
    }
    if (bits >= 5 || ((acc << (8 - bits)) & 0xFF))
        return false;
    return true;
}

QString encodeBech32Internal(const QString &hrp, const QByteArray &data) {
    QVector<int> words;
    convertBits(data, 8, 5, true, &words);
    QVector<int> values = hrpExpand(hrp);
    values += words;
    for (int i = 0; i < 6; ++i)
        values.append(0);
    const quint32 mod = polymod(values) ^ 1;
    QVector<int> checksum;
    for (int i = 0; i < 6; ++i)
        checksum.append((mod >> (5 * (5 - i))) & 31);
    QString out = hrp + QLatin1Char('1');
    for (int w : words)
        out += QLatin1Char(kBech32Charset[w]);
    for (int c : checksum)
        out += QLatin1Char(kBech32Charset[c]);
    return out;
}

} // namespace

QByteArray hexToBytes(const QString &hex, bool *ok) {
    const QString trimmed = hex.trimmed();
    bool valid = trimmed.size() % 2 == 0;
    for (const QChar c : trimmed) {
        if (!c.isDigit() && !(c >= 'a' && c <= 'f') && !(c >= 'A' && c <= 'F')) {
            valid = false;
            break;
        }
    }
    if (ok)
        *ok = valid;
    return valid ? QByteArray::fromHex(trimmed.toLatin1()) : QByteArray();
}

QString bytesToHex(const QByteArray &bytes) {
    return QString::fromLatin1(bytes.toHex());
}

bool isValidHex(const QString &hex, int expectedBytes) {
    bool ok = false;
    const QByteArray bytes = hexToBytes(hex, &ok);
    return ok && bytes.size() == expectedBytes;
}

bool createSeckey(QByteArray *seckey) {
    for (int attempt = 0; attempt < 32; ++attempt) {
        const QByteArray candidate = randomBytes(32);
        const U256 k = fromBytes(candidate);
        if (!isZero(k) && cmp(k, N) < 0) {
            *seckey = candidate;
            return true;
        }
    }
    return false;
}

bool derivePubkey(const QByteArray &seckey, QByteArray *pubkey) {
    if (seckey.size() != 32)
        return false;
    const U256 d = fromBytes(seckey);
    if (isZero(d) || cmp(d, N) >= 0)
        return false;
    const Affine p = toAffine(scalarMult(d, generator()));
    if (p.inf)
        return false;
    *pubkey = toBytes(p.x);
    return true;
}

bool signSchnorr(const QByteArray &msg32, const QByteArray &seckey, QByteArray *sig64,
                 const QByteArray &aux32) {
    if (msg32.size() != 32 || seckey.size() != 32)
        return false;
    U256 d = fromBytes(seckey);
    if (isZero(d) || cmp(d, N) >= 0)
        return false;
    const Affine pubPoint = toAffine(scalarMult(d, generator()));
    if (pubPoint.inf)
        return false;
    const QByteArray pubkey = toBytes(pubPoint.x);
    if (pubPoint.y.w[0] & 1)
        d = subRaw(N, d);
    const QByteArray dbytes = toBytes(d);

    QByteArray aux = aux32.size() == 32 ? aux32 : QByteArray(32, '\0');
    const QByteArray auxHash = taggedHash("BIP0340/aux", aux);
    QByteArray t(32, '\0');
    for (int i = 0; i < 32; ++i)
        t[i] = static_cast<char>(dbytes[i] ^ auxHash[i]);
    const QByteArray rand = taggedHash("BIP0340/nonce", t + pubkey + msg32);
    U256 k = fromBytes(rand);
    if (cmp(k, N) >= 0)
        k = subRaw(k, N);
    if (isZero(k))
        return false;
    const Point rPoint = scalarMult(k, generator());
    const Affine rAffine = toAffine(rPoint);
    if (rAffine.inf)
        return false;
    if (rAffine.y.w[0] & 1)
        k = subRaw(N, k);
    const QByteArray rx = toBytes(rAffine.x);
    const QByteArray eHash = taggedHash("BIP0340/challenge", rx + pubkey + msg32);
    U256 e = fromBytes(eHash);
    if (cmp(e, N) >= 0)
        e = subRaw(e, N);
    const Mont &m = mont();
    const U256 s = m.addMod(m.mulMod(e, d), k);
    *sig64 = rx + toBytes(s);
    return sig64->size() == 64;
}

bool verifySchnorr(const QByteArray &msg32, const QByteArray &pubkey32, const QByteArray &sig64) {
    if (msg32.size() != 32 || pubkey32.size() != 32 || sig64.size() != 64)
        return false;
    const U256 r = fromBytes(sig64.left(32));
    const U256 s = fromBytes(sig64.mid(32, 32));
    if (cmp(r, P) >= 0 || cmp(s, N) >= 0)
        return false;
    Point pubPoint;
    if (!liftX(fromBytes(pubkey32), &pubPoint))
        return false;
    U256 e = fromBytes(taggedHash("BIP0340/challenge", sig64.left(32) + pubkey32 + msg32));
    if (cmp(e, N) >= 0)
        e = subRaw(e, N);
    const Point sG = scalarMult(s, generator());
    const Point eP = scalarMult(e, pubPoint);
    const Point rPoint = pointAdd(sG, pointNegate(eP));
    if (rPoint.inf)
        return false;
    const Affine rAffine = toAffine(rPoint);
    if (rAffine.inf || (rAffine.y.w[0] & 1))
        return false;
    return equal(rAffine.x, r);
}

namespace {

QByteArray hmacSha256(const QByteArray &key, const QByteArray &data) {
    return QMessageAuthenticationCode::hash(data, key, QCryptographicHash::Sha256);
}

QByteArray chacha20(const QByteArray &key, const QByteArray &nonce, const QByteArray &data) {
    if (key.size() != 32 || nonce.size() != 12 || data.size() > std::numeric_limits<int>::max() - 16)
        return {};
    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> ctx(EVP_CIPHER_CTX_new(),
                                                                        EVP_CIPHER_CTX_free);
    if (!ctx)
        return {};
    unsigned char iv[16] = {0};
    std::memcpy(iv + 4, nonce.constData(), 12);
    if (EVP_EncryptInit_ex(ctx.get(), EVP_chacha20(), nullptr,
                           reinterpret_cast<const unsigned char *>(key.constData()), iv)
        != 1)
        return {};
    QByteArray out(data.size() + 16, '\0');
    int written = 0;
    int finalWritten = 0;
    if (EVP_EncryptUpdate(ctx.get(), reinterpret_cast<unsigned char *>(out.data()), &written,
                          reinterpret_cast<const unsigned char *>(data.constData()), data.size())
        != 1)
        return {};
    if (EVP_EncryptFinal_ex(ctx.get(), reinterpret_cast<unsigned char *>(out.data()) + written,
                            &finalWritten)
        != 1)
        return {};
    out.resize(written + finalWritten);
    return out;
}

bool aes256Cbc(bool encrypt, const QByteArray &key, const QByteArray &iv, const QByteArray &data,
               QByteArray *out) {
    if (key.size() != 32 || iv.size() != 16 || data.size() > std::numeric_limits<int>::max() - 16)
        return false;
    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> ctx(EVP_CIPHER_CTX_new(),
                                                                        EVP_CIPHER_CTX_free);
    if (!ctx)
        return false;
    if (EVP_CipherInit_ex(ctx.get(), EVP_aes_256_cbc(), nullptr,
                          reinterpret_cast<const unsigned char *>(key.constData()),
                          reinterpret_cast<const unsigned char *>(iv.constData()), encrypt ? 1 : 0)
        != 1)
        return false;
    QByteArray result(data.size() + 16, '\0');
    int written = 0;
    int finalWritten = 0;
    if (EVP_CipherUpdate(ctx.get(), reinterpret_cast<unsigned char *>(result.data()), &written,
                         reinterpret_cast<const unsigned char *>(data.constData()), data.size())
        != 1)
        return false;
    if (EVP_CipherFinal_ex(ctx.get(), reinterpret_cast<unsigned char *>(result.data()) + written,
                           &finalWritten)
        != 1)
        return false;
    result.resize(written + finalWritten);
    *out = result;
    return true;
}

quint64 calcPaddedLen(quint64 len) {
    if (len <= 32)
        return 32;
    quint64 nextPower = 1;
    while (nextPower <= len - 1) {
        if (nextPower > (std::numeric_limits<quint64>::max() >> 1))
            return 0;
        nextPower <<= 1;
    }
    const quint64 chunk = nextPower <= 256 ? 32 : nextPower / 8;
    return chunk * ((len - 1) / chunk + 1);
}

QByteArray nip44ConversationKey(const QByteArray &seckey, const QByteArray &pubkey32) {
    QByteArray shared;
    if (!ecdhSharedX(seckey, pubkey32, &shared))
        return {};
    return hmacSha256(QByteArrayLiteral("nip44-v2"), shared);
}

QByteArray nip44MessageKeys(const QByteArray &conversationKey, const QByteArray &nonce) {
    if (conversationKey.size() != 32 || nonce.size() != 32)
        return {};
    QByteArray out;
    QByteArray previous;
    for (quint8 counter = 1; out.size() < 76; ++counter) {
        previous = hmacSha256(conversationKey, previous + nonce + QByteArray(1, static_cast<char>(counter)));
        out += previous;
    }
    return out.left(76);
}

bool nip44Pad(const QByteArray &plain, QByteArray *padded) {
    const quint64 len = static_cast<quint64>(plain.size());
    if (len == 0 || len > std::numeric_limits<quint32>::max())
        return false;
    const quint64 paddedLen = calcPaddedLen(len);
    if (paddedLen == 0 || paddedLen > std::numeric_limits<quint32>::max())
        return false;
    QByteArray out;
    if (len <= 0xFFFF) {
        out.append(static_cast<char>((len >> 8) & 0xFF));
        out.append(static_cast<char>(len & 0xFF));
    } else {
        out.append('\0');
        out.append('\0');
        out.append(static_cast<char>((len >> 24) & 0xFF));
        out.append(static_cast<char>((len >> 16) & 0xFF));
        out.append(static_cast<char>((len >> 8) & 0xFF));
        out.append(static_cast<char>(len & 0xFF));
    }
    out += plain;
    out += QByteArray(static_cast<qsizetype>(paddedLen - len), '\0');
    *padded = out;
    return true;
}

bool nip44Unpad(const QByteArray &padded, QByteArray *plain) {
    if (padded.size() < 2)
        return false;
    quint64 len = 0;
    int prefix = 0;
    if (static_cast<unsigned char>(padded[0]) == 0 && static_cast<unsigned char>(padded[1]) == 0) {
        if (padded.size() < 6)
            return false;
        prefix = 6;
        len = (static_cast<quint64>(static_cast<unsigned char>(padded[2])) << 24)
              | (static_cast<quint64>(static_cast<unsigned char>(padded[3])) << 16)
              | (static_cast<quint64>(static_cast<unsigned char>(padded[4])) << 8)
              | static_cast<quint64>(static_cast<unsigned char>(padded[5]));
        if (len < 0x10000)
            return false;
    } else {
        prefix = 2;
        len = (static_cast<quint64>(static_cast<unsigned char>(padded[0])) << 8)
              | static_cast<quint64>(static_cast<unsigned char>(padded[1]));
        if (len == 0)
            return false;
    }
    const quint64 paddedLen = calcPaddedLen(len);
    if (paddedLen == 0 || static_cast<quint64>(padded.size()) != static_cast<quint64>(prefix) + paddedLen)
        return false;
    const int end = prefix + static_cast<int>(len);
    for (int i = end; i < padded.size(); ++i) {
        if (padded[i] != '\0')
            return false;
    }
    *plain = padded.mid(prefix, static_cast<int>(len));
    return true;
}

} // namespace

bool ecdhSharedX(const QByteArray &seckey, const QByteArray &pubkey32, QByteArray *sharedX) {
    if (seckey.size() != 32 || pubkey32.size() != 32)
        return false;
    const U256 d = fromBytes(seckey);
    if (isZero(d) || cmp(d, N) >= 0)
        return false;
    Point pubPoint;
    if (!liftX(fromBytes(pubkey32), &pubPoint))
        return false;
    const Affine shared = toAffine(scalarMult(d, pubPoint));
    if (shared.inf)
        return false;
    *sharedX = toBytes(shared.x);
    return true;
}

bool nip04Encrypt(const QString &plaintext, const QByteArray &seckey, const QByteArray &pubkey32,
                  QString *payload) {
    QByteArray shared;
    if (!ecdhSharedX(seckey, pubkey32, &shared))
        return false;
    const QByteArray iv = randomBytes(16);
    QByteArray cipher;
    if (!aes256Cbc(true, shared, iv, plaintext.toUtf8(), &cipher))
        return false;
    *payload = QString::fromLatin1(cipher.toBase64() + "?iv=" + iv.toBase64());
    return true;
}

bool nip04Decrypt(const QString &payload, const QByteArray &seckey, const QByteArray &pubkey32,
                  QString *plaintext) {
    const QString trimmed = payload.trimmed();
    const qsizetype marker = trimmed.lastIndexOf(QStringLiteral("?iv="));
    if (marker <= 0)
        return false;
    const QByteArray cipher = QByteArray::fromBase64(trimmed.left(marker).toLatin1(),
                                                     QByteArray::AbortOnBase64DecodingErrors);
    const QByteArray iv = QByteArray::fromBase64(trimmed.mid(marker + 4).toLatin1(),
                                                 QByteArray::AbortOnBase64DecodingErrors);
    if (cipher.isEmpty() || iv.size() != 16)
        return false;
    QByteArray shared;
    if (!ecdhSharedX(seckey, pubkey32, &shared))
        return false;
    QByteArray plain;
    if (!aes256Cbc(false, shared, iv, cipher, &plain))
        return false;
    *plaintext = QString::fromUtf8(plain);
    return true;
}

bool nip44Encrypt(const QString &plaintext, const QByteArray &seckey, const QByteArray &pubkey32,
                  QString *payload, const QByteArray &nonce) {
    const QByteArray conversationKey = nip44ConversationKey(seckey, pubkey32);
    if (conversationKey.isEmpty())
        return false;
    if (!nonce.isEmpty() && nonce.size() != 32)
        return false;
    const QByteArray messageNonce = nonce.isEmpty() ? randomBytes(32) : nonce;
    const QByteArray keys = nip44MessageKeys(conversationKey, messageNonce);
    if (keys.size() != 76)
        return false;
    QByteArray padded;
    if (!nip44Pad(plaintext.toUtf8(), &padded))
        return false;
    const QByteArray ciphertext = chacha20(keys.left(32), keys.mid(32, 12), padded);
    if (ciphertext.size() != padded.size())
        return false;
    const QByteArray mac = hmacSha256(keys.mid(44, 32), messageNonce + ciphertext);
    if (mac.size() != 32)
        return false;
    const QByteArray decoded = QByteArray(1, 2) + messageNonce + ciphertext + mac;
    *payload = QString::fromLatin1(decoded.toBase64());
    return true;
}

bool nip44Decrypt(const QString &payload, const QByteArray &seckey, const QByteArray &pubkey32,
                  QString *plaintext) {
    if (payload.isEmpty() || payload.startsWith(QLatin1Char('#')) || payload.size() < 132
        || payload.size() % 4 != 0)
        return false;
    bool ascii = true;
    for (const QChar ch : payload) {
        if (ch.unicode() > 0x7F) {
            ascii = false;
            break;
        }
    }
    if (!ascii)
        return false;
    const QByteArray decoded = QByteArray::fromBase64(payload.toLatin1(),
                                                      QByteArray::AbortOnBase64DecodingErrors);
    if (decoded.size() < 99 || static_cast<unsigned char>(decoded[0]) != 2)
        return false;
    const QByteArray messageNonce = decoded.mid(1, 32);
    const QByteArray ciphertext = decoded.mid(33, decoded.size() - 65);
    const QByteArray mac = decoded.right(32);
    const QByteArray conversationKey = nip44ConversationKey(seckey, pubkey32);
    if (conversationKey.isEmpty())
        return false;
    const QByteArray keys = nip44MessageKeys(conversationKey, messageNonce);
    if (keys.size() != 76)
        return false;
    const QByteArray expected = hmacSha256(keys.mid(44, 32), messageNonce + ciphertext);
    if (expected.size() != 32
        || CRYPTO_memcmp(expected.constData(), mac.constData(), 32) != 0)
        return false;
    const QByteArray padded = chacha20(keys.left(32), keys.mid(32, 12), ciphertext);
    if (padded.size() != ciphertext.size())
        return false;
    QByteArray plain;
    if (!nip44Unpad(padded, &plain))
        return false;
    const QString text = QString::fromUtf8(plain);
    if (text.toUtf8() != plain)
        return false;
    *plaintext = text;
    return true;
}

QString encodeBech32(const QString &hrp, const QByteArray &data) {
    return encodeBech32Internal(hrp, data);
}

Entity decodeBech32(const QString &text) {
    Entity entity;
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return entity;
    bool hasLower = false, hasUpper = false;
    for (const QChar c : trimmed) {
        if (c >= 'a' && c <= 'z')
            hasLower = true;
        else if (c >= 'A' && c <= 'Z')
            hasUpper = true;
        else if (c < '0' || c > '9')
            return entity;
    }
    if (hasLower && hasUpper)
        return entity;
    const QString lower = trimmed.toLower();
    const int sep = lower.lastIndexOf('1');
    if (sep < 1 || sep + 7 > lower.size())
        return entity;
    const QString hrp = lower.left(sep);
    QVector<int> values;
    for (int i = sep + 1; i < lower.size(); ++i) {
        const int idx = QString(kBech32Charset).indexOf(lower[i]);
        if (idx < 0)
            return entity;
        values.append(idx);
    }
    QVector<int> expanded = hrpExpand(hrp);
    expanded += values;
    if (polymod(expanded) != 1)
        return entity;
    values.resize(values.size() - 6);
    QByteArray bytes;
    if (!convert5To8(values, &bytes))
        return entity;
    entity.hrp = hrp;
    entity.data = bytes;

    if (hrp == "npub" || hrp == "nsec") {
        if (bytes.size() != 32)
            return entity;
        if (hrp == "npub")
            entity.pubkey = bytes;
        entity.valid = true;
    } else if (hrp == "note") {
        if (bytes.size() != 32)
            return entity;
        entity.eventId = bytes;
        entity.valid = true;
    } else if (hrp == "ncryptsec") {
        // NIP-49: the payload is opaque here, the decryptor validates it.
        if (bytes.size() != 91)
            return entity;
        entity.valid = true;
    } else if (hrp == "nprofile" || hrp == "nevent" || hrp == "naddr") {
        int offset = 0;
        bool sawPrimary = false;
        while (offset + 2 <= bytes.size()) {
            const int type = static_cast<unsigned char>(bytes[offset]);
            const int len = static_cast<unsigned char>(bytes[offset + 1]);
            offset += 2;
            if (offset + len > bytes.size())
                return Entity{};
            const QByteArray value = bytes.mid(offset, len);
            offset += len;
            if (hrp == "nprofile") {
                if (type == 0 && len == 32) {
                    entity.pubkey = value;
                    sawPrimary = true;
                } else if (type == 1) {
                    entity.relays << QString::fromUtf8(value);
                }
            } else if (hrp == "nevent") {
                if (type == 0 && len == 32) {
                    entity.eventId = value;
                    sawPrimary = true;
                } else if (type == 1) {
                    entity.relays << QString::fromUtf8(value);
                } else if (type == 2 && len == 32) {
                    entity.pubkey = value;
                } else if (type == 3 && len == 4) {
                    entity.kind = (static_cast<int>(static_cast<unsigned char>(value[0])) << 24)
                                  | (static_cast<int>(static_cast<unsigned char>(value[1])) << 16)
                                  | (static_cast<int>(static_cast<unsigned char>(value[2])) << 8)
                                  | static_cast<int>(static_cast<unsigned char>(value[3]));
                }
            } else if (hrp == "naddr") {
                if (type == 0) {
                    entity.identifier = QString::fromUtf8(value);
                    sawPrimary = true;
                } else if (type == 1) {
                    entity.relays << QString::fromUtf8(value);
                } else if (type == 2 && len == 32) {
                    entity.pubkey = value;
                } else if (type == 3 && len == 4) {
                    entity.kind = (static_cast<int>(static_cast<unsigned char>(value[0])) << 24)
                                  | (static_cast<int>(static_cast<unsigned char>(value[1])) << 16)
                                  | (static_cast<int>(static_cast<unsigned char>(value[2])) << 8)
                                  | static_cast<int>(static_cast<unsigned char>(value[3]));
                }
            }
        }
        if (hrp == "nprofile")
            entity.valid = sawPrimary;
        else if (hrp == "nevent")
            entity.valid = sawPrimary;
        else
            entity.valid = sawPrimary; // naddr needs its identifier TLV too
    }
    return entity;
}

namespace {

// HChaCha20 as used by XChaCha20: the 16-byte subkey for the core variant.
QByteArray hchacha20(const QByteArray &key, const QByteArray &nonce16) {
    if (key.size() != 32 || nonce16.size() != 16)
        return {};
    QVector<quint32> state(16, 0);
    state[0] = 0x61707865;
    state[1] = 0x3320646e;
    state[2] = 0x79622d32;
    state[3] = 0x6b206574;
    for (int i = 0; i < 8; ++i) {
        state[4 + i] = static_cast<quint32>(static_cast<unsigned char>(key[4 * i]))
                       | (static_cast<quint32>(static_cast<unsigned char>(key[4 * i + 1])) << 8)
                       | (static_cast<quint32>(static_cast<unsigned char>(key[4 * i + 2])) << 16)
                       | (static_cast<quint32>(static_cast<unsigned char>(key[4 * i + 3])) << 24);
    }
    for (int i = 0; i < 4; ++i) {
        state[12 + i] = static_cast<quint32>(static_cast<unsigned char>(nonce16[4 * i]))
                        | (static_cast<quint32>(static_cast<unsigned char>(nonce16[4 * i + 1])) << 8)
                        | (static_cast<quint32>(static_cast<unsigned char>(nonce16[4 * i + 2])) << 16)
                        | (static_cast<quint32>(static_cast<unsigned char>(nonce16[4 * i + 3])) << 24);
    }
    const auto rotl = [](quint32 v, int c) { return static_cast<quint32>((v << c) | (v >> (32 - c))); };
    const auto quarter = [&rotl](quint32 &a, quint32 &b, quint32 &c, quint32 &d) {
        a += b;
        d ^= a;
        d = rotl(d, 16);
        c += d;
        b ^= c;
        b = rotl(b, 12);
        a += b;
        d ^= a;
        d = rotl(d, 8);
        c += d;
        b ^= c;
        b = rotl(b, 7);
    };
    for (int round = 0; round < 10; ++round) {
        quarter(state[0], state[4], state[8], state[12]);
        quarter(state[1], state[5], state[9], state[13]);
        quarter(state[2], state[6], state[10], state[14]);
        quarter(state[3], state[7], state[11], state[15]);
        quarter(state[0], state[5], state[10], state[15]);
        quarter(state[1], state[6], state[11], state[12]);
        quarter(state[2], state[7], state[8], state[13]);
        quarter(state[3], state[4], state[9], state[14]);
    }
    QByteArray out;
    out.reserve(32);
    for (int i : {0, 1, 2, 3, 12, 13, 14, 15}) {
        const quint32 word = state[i];
        out += static_cast<char>(word & 0xff);
        out += static_cast<char>((word >> 8) & 0xff);
        out += static_cast<char>((word >> 16) & 0xff);
        out += static_cast<char>((word >> 24) & 0xff);
    }
    return out;
}

bool xchacha20Poly1305(bool encrypt, const QByteArray &key, const QByteArray &nonce24,
                       const QByteArray &aad, const QByteArray &input, QByteArray *output) {
    if (key.size() != 32 || nonce24.size() != 24)
        return false;
    if (!encrypt && input.size() < 16)
        return false;
    const QByteArray subkey = hchacha20(key, nonce24.left(16));
    if (subkey.size() != 32)
        return false;
    QByteArray nonce12(12, '\0');
    std::memcpy(nonce12.data() + 4, nonce24.constData() + 16, 8);
    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> ctx(EVP_CIPHER_CTX_new(),
                                                                        EVP_CIPHER_CTX_free);
    if (!ctx)
        return false;
    const int mode = encrypt ? 1 : 0;
    if (EVP_CipherInit_ex(ctx.get(), EVP_chacha20_poly1305(), nullptr, nullptr, nullptr, mode) != 1
        || EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_AEAD_SET_IVLEN, 12, nullptr) != 1
        || EVP_CipherInit_ex(ctx.get(), nullptr, nullptr,
                             reinterpret_cast<const unsigned char *>(subkey.constData()),
                             reinterpret_cast<const unsigned char *>(nonce12.constData()), mode) != 1)
        return false;
    int aadWritten = 0;
    if (!aad.isEmpty()
        && EVP_CipherUpdate(ctx.get(), nullptr, &aadWritten,
                            reinterpret_cast<const unsigned char *>(aad.constData()),
                            aad.size()) != 1)
        return false;

    const QByteArray ciphertext = encrypt ? input : input.left(input.size() - 16);
    const QByteArray tag = encrypt ? QByteArray() : input.right(16);

    // The tag is only checked while decrypting, so hand it over before the final call.
    if (!encrypt
        && EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_AEAD_SET_TAG, 16,
                               const_cast<char *>(tag.constData())) != 1)
        return false;

    QByteArray plain(ciphertext.size() + 16, '\0');
    int written = 0;
    if (EVP_CipherUpdate(ctx.get(), reinterpret_cast<unsigned char *>(plain.data()), &written,
                         reinterpret_cast<const unsigned char *>(ciphertext.constData()),
                         ciphertext.size()) != 1)
        return false;
    int finalWritten = 0;
    if (EVP_CipherFinal_ex(ctx.get(), reinterpret_cast<unsigned char *>(plain.data()) + written,
                           &finalWritten) != 1)
        return false;
    plain.resize(written + finalWritten);

    if (encrypt) {
        QByteArray outTag(16, '\0');
        if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_AEAD_GET_TAG, 16, outTag.data()) != 1)
            return false;
        *output = plain + outTag;
    } else {
        *output = plain;
    }
    return true;
}

bool scryptKey(const QString &password, const QByteArray &salt, quint8 logN, QByteArray *key) {
    if (salt.size() < 8 || salt.size() > 64 || logN < 1 || logN > 30)
        return false;
    const QString normalized = password.normalized(QString::NormalizationForm_KC);
    const QByteArray utf8 = normalized.toUtf8();
    QByteArray out(32, '\0');
    const quint64 N = quint64(1) << logN;
    if (EVP_PBE_scrypt(utf8.constData(), static_cast<size_t>(utf8.size()),
                       reinterpret_cast<const unsigned char *>(salt.constData()),
                       static_cast<size_t>(salt.size()), N, 8, 1,
                       1024ull * 1024ull * 1024ull,
                       reinterpret_cast<unsigned char *>(out.data()),
                       static_cast<size_t>(out.size())) != 1)
        return false;
    *key = out;
    return true;
}

} // namespace

QString encryptNcryptsec(const QByteArray &seckey, const QString &password, quint8 logN) {
    if (seckey.size() != 32)
        return {};
    const QByteArray salt = randomBytes(16);
    const QByteArray nonce = randomBytes(24);
    const quint8 security = 0x02;
    QByteArray key;
    if (!scryptKey(password, salt, logN, &key))
        return {};
    QByteArray cipher;
    if (!xchacha20Poly1305(true, key, nonce, QByteArray(1, static_cast<char>(security)), seckey, &cipher))
        return {};
    QByteArray data;
    data += static_cast<char>(0x02);
    data += static_cast<char>(logN);
    data += salt;
    data += nonce;
    data += static_cast<char>(security);
    data += cipher;
    if (data.size() != 91)
        return {};
    return encodeBech32(QStringLiteral("ncryptsec"), data);
}

bool decryptNcryptsec(const QString &token, const QString &password, QByteArray *seckey) {
    const Entity entity = decodeBech32(token.trimmed());
    if (!entity.valid || entity.hrp != QLatin1String("ncryptsec") || entity.data.size() != 91)
        return false;
    const QByteArray data = entity.data;
    if (static_cast<unsigned char>(data[0]) != 0x02)
        return false;
    const quint8 logN = static_cast<quint8>(data[1]);
    const QByteArray salt = data.mid(2, 16);
    const QByteArray nonce = data.mid(18, 24);
    const QByteArray aad = data.mid(42, 1);
    const QByteArray cipher = data.mid(43);
    QByteArray key;
    if (!scryptKey(password, salt, logN, &key))
        return false;
    QByteArray plain;
    if (!xchacha20Poly1305(false, key, nonce, aad, cipher, &plain) || plain.size() != 32)
        return false;
    *seckey = plain;
    return true;
}

QString encodeNpub(const QByteArray &pubkey) { return encodeBech32("npub", pubkey); }
QString encodeNsec(const QByteArray &seckey) { return encodeBech32("nsec", seckey); }
QString encodeNote(const QByteArray &eventId) { return encodeBech32("note", eventId); }

QString encodeNevent(const QByteArray &eventId, const QStringList &relays, const QByteArray &author) {
    QByteArray data;
    data += static_cast<char>(0);
    data += static_cast<char>(eventId.size());
    data += eventId;
    for (const QString &relay : relays) {
        const QByteArray bytes = relay.toUtf8();
        if (bytes.size() > 255)
            continue;
        data += static_cast<char>(1);
        data += static_cast<char>(bytes.size());
        data += bytes;
    }
    if (author.size() == 32) {
        data += static_cast<char>(2);
        data += static_cast<char>(32);
        data += author;
    }
    return encodeBech32("nevent", data);
}

namespace {

// One NIP-19 TLV entry: type and length are one byte each.
void tlv(QByteArray *out, quint8 type, const QByteArray &value) {
    out->append(static_cast<char>(type));
    out->append(static_cast<char>(value.size()));
    out->append(value);
}

void tlvRelays(QByteArray *out, const QStringList &relays) {
    for (const QString &relay : relays) {
        const QByteArray bytes = relay.toUtf8();
        if (bytes.isEmpty() || bytes.size() > 255)
            continue;
        tlv(out, 1, bytes);
    }
}

} // namespace

QString encodeNprofile(const QByteArray &pubkey, const QStringList &relays) {
    if (pubkey.size() != 32)
        return {};
    QByteArray data;
    tlv(&data, 0, pubkey);
    tlvRelays(&data, relays);
    return encodeBech32("nprofile", data);
}

QString encodeNaddr(int kind, const QByteArray &pubkey, const QString &identifier,
                    const QStringList &relays) {
    if (pubkey.size() != 32 || kind < 0 || kind > 0xFFFFFFFFu)
        return {};
    QByteArray data;
    tlv(&data, 0, identifier.toUtf8());
    tlvRelays(&data, relays);
    tlv(&data, 2, pubkey);
    QByteArray kindBytes;
    kindBytes.append(static_cast<char>((kind >> 24) & 0xFF));
    kindBytes.append(static_cast<char>((kind >> 16) & 0xFF));
    kindBytes.append(static_cast<char>((kind >> 8) & 0xFF));
    kindBytes.append(static_cast<char>(kind & 0xFF));
    tlv(&data, 3, kindBytes);
    return encodeBech32("naddr", data);
}

Entity parseInput(const QString &text) {
    const QString trimmed = text.trimmed();
    Entity entity;
    const QString prefix = trimmed.toLower();
    if (prefix.startsWith("nsec") || prefix.startsWith("npub") || prefix.startsWith("note")
        || prefix.startsWith("nevent") || prefix.startsWith("nprofile") || prefix.startsWith("naddr")) {
        return decodeBech32(trimmed);
    }
    // Raw hex: a 64-character key, or 128-character signature.
    bool ok = false;
    const QByteArray bytes = hexToBytes(trimmed, &ok);
    if (ok && (bytes.size() == 32 || bytes.size() == 64)) {
        entity.hrp = bytes.size() == 32 ? "hex" : "hex64";
        entity.data = bytes;
        entity.valid = true;
    }
    return entity;
}

} // namespace nostr
