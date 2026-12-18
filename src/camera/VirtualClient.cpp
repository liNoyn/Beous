#include "camera/VirtualClient.h"

#include <array>
#include <chrono>
#include <cstring>
#include <random>
#include <stdexcept>
#include <vector>

#include <nlohmann/json.hpp>

#include <windows.h>
#include <bcrypt.h>

#include "ll/api/service/Bedrock.h"
#include "mc/deps/certificates/WebKey.h"
#include "mc/network/NetworkIdentifier.h"
#include "mc/network/NetworkSystem.h"

namespace beous {

namespace {

void putVarUInt(std::string& out, std::uint64_t v) {
    while (v > 0x7f) {
        out.push_back(static_cast<char>((v & 0x7f) | 0x80));
        v >>= 7;
    }
    out.push_back(static_cast<char>(v));
}

void putZigZag(std::string& out, std::int64_t v) {
    putVarUInt(out, (static_cast<std::uint64_t>(v) << 1) ^ static_cast<std::uint64_t>(v >> 63));
}

void putLE32(std::string& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>(v >> (8 * i)));
}

void putBE32(std::string& out, std::uint32_t v) {
    for (int i = 3; i >= 0; --i) out.push_back(static_cast<char>(v >> (8 * i)));
}

struct Reader {
    std::string_view d;
    std::size_t      i = 0;
    bool             ok = true;
    std::uint64_t    uv() {
        std::uint64_t v = 0;
        for (int s = 0; s < 70; s += 7) {
            if (i >= d.size()) {
                ok = false;
                return 0;
            }
            auto b = static_cast<std::uint8_t>(d[i++]);
            v |= static_cast<std::uint64_t>(b & 0x7f) << s;
            if (!(b & 0x80)) return v;
        }
        ok = false;
        return 0;
    }
    std::int64_t sv() {
        auto u = uv();
        return static_cast<std::int64_t>((u >> 1) ^ (0 - (u & 1)));
    }
    std::uint8_t byte() {
        if (i >= d.size()) {
            ok = false;
            return 0;
        }
        return static_cast<std::uint8_t>(d[i++]);
    }
    std::uint32_t be32() {
        std::uint32_t v = 0;
        for (int k = 0; k < 4; ++k) v = (v << 8) | byte();
        return v;
    }
};

std::string base64(std::string_view in, bool url) {
    static constexpr char std64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    static constexpr char url64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    char const*           t       = url ? url64 : std64;
    std::string           out;
    std::size_t           i = 0;
    for (; i + 2 < in.size(); i += 3) {
        std::uint32_t v = (std::uint8_t(in[i]) << 16) | (std::uint8_t(in[i + 1]) << 8) | std::uint8_t(in[i + 2]);
        out += {t[v >> 18], t[(v >> 12) & 63], t[(v >> 6) & 63], t[v & 63]};
    }
    if (i + 1 == in.size()) {
        std::uint32_t v = std::uint8_t(in[i]) << 16;
        out += {t[v >> 18], t[(v >> 12) & 63]};
        if (!url) out += "==";
    } else if (i + 2 == in.size()) {
        std::uint32_t v = (std::uint8_t(in[i]) << 16) | (std::uint8_t(in[i + 1]) << 8);
        out += {t[v >> 18], t[(v >> 12) & 63], t[(v >> 6) & 63]};
        if (!url) out += "=";
    }
    return out;
}

// One ES384 key pair per virtual client (Windows CNG), the way a self-signed Bedrock client signs its login.
class Es384 {
public:
    Es384() {
        if (BCryptOpenAlgorithmProvider(&mAlg, BCRYPT_ECDSA_P384_ALGORITHM, nullptr, 0) != 0
            || BCryptGenerateKeyPair(mAlg, &mKey, 384, 0) != 0 || BCryptFinalizeKeyPair(mKey, 0) != 0)
            throw std::runtime_error("ES384 key");
        ULONG size = 0;
        BCryptExportKey(mKey, nullptr, BCRYPT_ECCPUBLIC_BLOB, nullptr, 0, &size, 0);
        std::vector<unsigned char> blob(size);
        if (BCryptExportKey(mKey, nullptr, BCRYPT_ECCPUBLIC_BLOB, blob.data(), size, &size, 0) != 0)
            throw std::runtime_error("ES384 export");
        // SubjectPublicKeyInfo for a P-384 key: fixed prefix, then 04 || X || Y.
        static constexpr unsigned char prefix[] = {0x30, 0x76, 0x30, 0x10, 0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d,
                                                   0x02, 0x01, 0x06, 0x05, 0x2b, 0x81, 0x04, 0x00, 0x22, 0x03, 0x62,
                                                   0x00, 0x04};
        std::string der(reinterpret_cast<char const*>(prefix), sizeof(prefix));
        der.append(reinterpret_cast<char const*>(blob.data()) + sizeof(BCRYPT_ECCKEY_BLOB), 96);
        mPublic = base64(der, false);
    }
    ~Es384() {
        if (mKey) BCryptDestroyKey(mKey);
        if (mAlg) BCryptCloseAlgorithmProvider(mAlg, 0);
    }
    [[nodiscard]] std::string const& publicKey() const { return mPublic; }

    std::string jwt(nlohmann::ordered_json const& claims) const {
        nlohmann::ordered_json header{
            {"x5u", mPublic },
            {"alg", "ES384"}
        };
        std::string signing = base64(header.dump(), true) + "." + base64(claims.dump(), true);
        unsigned char hash[48];
        if (BCryptHash(BCRYPT_SHA384_ALG_HANDLE, nullptr, 0, (PUCHAR)signing.data(), (ULONG)signing.size(), hash, 48) != 0)
            throw std::runtime_error("SHA384");
        unsigned char sig[96];
        ULONG         n = 0;
        if (BCryptSignHash(mKey, nullptr, hash, 48, sig, 96, &n, 0) != 0 || n != 96) throw std::runtime_error("ES384 sign");
        return signing + "." + base64(std::string_view(reinterpret_cast<char*>(sig), 96), true);
    }

private:
    BCRYPT_ALG_HANDLE mAlg = nullptr;
    BCRYPT_KEY_HANDLE mKey = nullptr;
    std::string       mPublic;
};

std::string randomHex(std::size_t n) {
    // One per thread: the constructor (server thread) and login() (network thread) both call this.
    thread_local std::mt19937_64 rng{std::random_device{}()};
    static constexpr char        h[] = "0123456789ABCDEF";
    std::string            s;
    for (std::size_t i = 0; i < n; ++i) s.push_back(h[rng() & 15]);
    return s;
}

std::string randomUuid() {
    auto s = randomHex(32);
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    s[12] = '4';
    return s.substr(0, 8) + "-" + s.substr(8, 4) + "-" + s.substr(12, 4) + "-" + s.substr(16, 4) + "-" + s.substr(20);
}

std::string classicSkin() {
    std::string px(64 * 64 * 4, '\0');
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) {
            bool on = (y < 16 && x < 32) || (y >= 16 && y < 32 && x < 56) || (y >= 48 && x >= 16 && x < 48);
            if (!on) continue;
            auto o = static_cast<std::size_t>((y * 64 + x) * 4);
            px[o] = px[o + 1] = px[o + 2] = px[o + 3] = static_cast<char>(0xff);
        }
    return base64(px, false);
}

constexpr int kLogin = 1, kPlayStatus = 2, kS2CHandshake = 3, kC2SHandshake = 4, kDisconnect = 5,
              kPacksInfo = 6, kPackStack = 7, kPackResponse = 8, kStartGame = 11, kLevelChunk = 58,
              kRequestChunkRadius = 69, kSetLocalPlayerInitialized = 113, kNetworkStackLatency = 115,
              kClientCacheStatus = 129, kNetworkSettings = 143, kSubChunkRequest = 175,
              kRequestNetworkSettings = 193;

} // namespace

VirtualClient::VirtualClient(std::string name, int protocol, std::function<void(std::string const&)> log)
: mName(std::move(name)),
  mProtocol(protocol),
  mLog(std::move(log)),
  mUuid(randomUuid()) {}

void VirtualClient::send(std::string const& packet) {
    if (mPeer) mPeer->push(packet); // a local connection: one packet at a time, no batch framing, no compression
}

std::string VirtualClient::login() {
    static Es384 key; // one key for every virtual client of this process
    auto         now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    nlohmann::ordered_json token{
        {"aud",     "api://auth-minecraft-services/multiplayer"},
        {"xid",     ""                                         },
        {"leguuid", mUuid                                      },
        {"iss",     "self"                                     },
        {"mid",     randomHex(16)                              },
        {"exp",     now + 86400                                },
        {"iat",     now                                        },
        {"xname",   mName                                      },
        {"cpk",     key.publicKey()                            },
        {"ap",      7                                          }
    };
    nlohmann::ordered_json auth{
        {"Token",              key.jwt(token)},
        {"AuthenticationType", 2             },
        {"Certificate",        ""            }
    };
    static std::string     skin = classicSkin();
    auto                   b64  = [](std::string_view s) { return base64(s, false); };
    nlohmann::ordered_json cd{
        {"AnimatedImageData",             nlohmann::json::array()                                        },
        {"ArmSize",                       "wide"                                                         },
        {"CapeData",                      ""                                                             },
        {"CapeId",                        ""                                                             },
        {"CapeImageHeight",               0                                                              },
        {"CapeImageWidth",                0                                                              },
        {"CapeOnClassicSkin",             false                                                          },
        {"ClientEditorConnectionIntent",  2                                                              },
        {"ClientIsEditorCapable",         true                                                           },
        {"ClientRandomId",                static_cast<std::int64_t>(std::random_device{}()) << 20        },
        {"CompatibleWithClientSideChunkGen", false                                                       },
        {"CurrentInputMode",              1                                                              },
        {"DefaultInputMode",              1                                                              },
        {"DeviceId",                      kDeviceId                                                      },
        {"DeviceModel",                   "Beous virtual camera"                                         },
        {"DeviceOS",                      8                                                              },
        {"FilterProfanity",               true                                                           },
        {"GameVersion",                   "1.26.60"                                                      },
        {"GraphicsMode",                  1                                                              },
        {"GuiScale",                      -1                                                             },
        {"LanguageCode",                  "ja_JP"                                                        },
        {"MaxViewDistance",               96                                                             },
        {"MemoryTier",                    4                                                              },
        {"OverrideSkin",                  false                                                          },
        {"PersonaPieces",                 nlohmann::json::array()                                        },
        {"PersonaSkin",                   false                                                          },
        {"PieceTintColors",               nlohmann::json::array()                                        },
        {"PlatformOfflineId",             ""                                                             },
        {"PlatformOnlineId",              ""                                                             },
        {"PlatformType",                  0                                                              },
        {"PremiumSkin",                   false                                                          },
        {"ProfileHash",                   b64(randomHex(32))                                             },
        {"SelfSignedId",                  mUuid                                                          },
        {"ServerAddress",                 "127.0.0.1:19132"                                              },
        {"SkinAnimationData",             ""                                                             },
        {"SkinColor",                     "#0"                                                           },
        {"SkinData",                      skin                                                           },
        {"SkinGeometryData",              b64("null")                                                    },
        {"SkinGeometryDataEngineVersion", b64("0.0.0")                                                   },
        {"SkinId",                        mUuid + ".Custom"                                              },
        {"SkinImageHeight",               64                                                             },
        {"SkinImageWidth",                64                                                             },
        {"SkinResourcePatch",             b64(R"({"geometry":{"default":"geometry.humanoid.custom"}})") },
        {"ThirdPartyName",                mName                                                          },
        {"TrustedSkin",                   false                                                          },
        {"UIProfile",                     0                                                              }
    };
    std::string authText = auth.dump(), cdText = key.jwt(cd);
    std::string body;
    putLE32(body, static_cast<std::uint32_t>(authText.size()));
    body += authText;
    putLE32(body, static_cast<std::uint32_t>(cdText.size()));
    body += cdText;
    std::string pkt;
    putVarUInt(pkt, kLogin);
    putBE32(pkt, static_cast<std::uint32_t>(mProtocol));
    putVarUInt(pkt, body.size());
    pkt += body;
    return pkt;
}

void VirtualClient::requestRadius(int radius) {
    askedRadius = radius;
    std::string p;
    putVarUInt(p, kRequestChunkRadius);
    putZigZag(p, radius);
    p.push_back(static_cast<char>(std::min(radius, 255)));
    send(p);
}

void VirtualClient::sendInput(float x, float y, float z) {
    // Shape copied from a real client standing still (2026-11-14): 8 floats, flags and modes, tick, fixed tail.
    static std::string const mid = [] {
        static constexpr unsigned char b[] = {0x02, 0x60, 0x64, 0x01, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        return std::string(reinterpret_cast<char const*>(b), sizeof(b));
    }();
    static std::string const tail = [] {
        std::string t(45, '\0');
        t[28] = static_cast<char>(0x80);
        t[32] = static_cast<char>(0x80);
        t[35] = static_cast<char>(0x80);
        t[36] = static_cast<char>(0x3f);
        return t;
    }();
    std::string p;
    putVarUInt(p, 144);
    float f[8] = {0, 0, x, y, z, 0, 0, 0};
    p.append(reinterpret_cast<char const*>(f), sizeof(f));
    p += mid;
    putVarUInt(p, ++mTick);
    p += tail;
    if (mPeer) mPeer->push(p);
}

bool VirtualClient::start() {
    auto network = ll::service::getNetworkSystem();
    if (!network) return false;
    mPeer          = std::make_shared<VirtualPeer>();
    auto weak      = weak_from_this();
    mPeer->onSend  = [weak](std::string const& data) {
        if (auto self = weak.lock()) self->onServerPacket(data);
    };
    NetworkIdentifier id = NetworkIdentifier::INVALID_ID(); // the default constructor is not exported
    id.mType             = NetworkIdentifier::Type::RakNet;
    static std::mt19937_64 rng{std::random_device{}()};
    id.mGuid             = RakNet::RakNetGUID(0xBE05000000000000ull | (rng() & 0xffffffffffffull), 0xffff);
    mHash                = id.getHash();
    if (!network->$onNewIncomingConnection(id, std::shared_ptr<NetworkPeer>(mPeer), std::nullopt)) return false;
    std::string pkt;
    putVarUInt(pkt, kRequestNetworkSettings);
    putBE32(pkt, static_cast<std::uint32_t>(mProtocol));
    send(pkt);
    return true;
}

// Called by BDS (its network thread) for every packet it sends to this player.
void VirtualClient::onServerPacket(std::string const& data) {
    Reader r{data};
    auto   pid = static_cast<int>(r.uv() & 1023);
    ++packets;
    bytes += data.size();
    if (pid == kLevelChunk) ++levelChunks;
    if (pid == 174) ++subChunks;
    if (pid == 156 && mLog) { // PacketViolationWarning: show its text
        std::string text;
        for (char ch : data) text.push_back(ch >= 32 && ch < 127 ? ch : '.');
        mLog(mName + ": violation warning " + text);
    }
    switch (pid) {
    case kNetworkSettings:
        send(login());
        break;
    case kS2CHandshake: { // a local connection is not encrypted: just acknowledge
        std::string p;
        putVarUInt(p, kC2SHandshake);
        send(p);
        [[fallthrough]];
    }
    case kPlayStatus: {
        if (pid == kPlayStatus) {
            auto status = r.be32();
            if (status == 3) { // PLAYER_SPAWN
                std::string p;
                putVarUInt(p, kSetLocalPlayerInitialized);
                putVarUInt(p, mRuntimeId.load());
                send(p);
                mSpawned = true;
                if (mLog) mLog(mName + ": spawned");
                break;
            }
            if (status != 0) { // not LOGIN_SUCCESS
                if (mLog) mLog(mName + ": PlayStatus " + std::to_string(status));
                break;
            }
        }
        if (!mCacheSent.exchange(true)) { // no blob cache: terrain arrives in full
            std::string p;
            putVarUInt(p, kClientCacheStatus);
            p.push_back(0);
            send(p);
        }
        break;
    }
    case kPacksInfo:
    case kPackStack: {
        // As a real client of this version sends it (copied 2026-11-14): a code, then the response as a string.
        std::string p;
        putVarUInt(p, kPackResponse);
        std::string text = pid == kPacksInfo ? "downloadingfinished" : "resourcepackstackfinished";
        p.push_back(pid == kPacksInfo ? 2 : 3);
        putVarUInt(p, text.size());
        p += text;
        send(p);
        break;
    }
    case kStartGame: {
        r.sv(); // unique id
        mRuntimeId = r.uv();
        requestRadius(std::min(chunkRadius, kJoinRadius));
        break;
    }
    case kLevelChunk: { // ask for every section of a chunk sent in request mode, like a real client looking around
        int  x = static_cast<int>(r.sv()), z = static_cast<int>(r.sv()), dim = static_cast<int>(r.sv());
        r.uv(); // sections
        bool request = r.byte() != 0;
        if (!r.ok || !request) break;
        int limit = static_cast<int>(r.sv());
        int lo    = dim == 0 ? -4 : 0;
        int count = dim == 0 ? 24 : dim == 1 ? 8 : 16;
        if (limit >= 0) count = std::min(count, limit + 1);
        std::string p;
        putVarUInt(p, kSubChunkRequest);
        putZigZag(p, dim);
        putVarUInt(p, static_cast<std::uint64_t>(count));
        for (int i = 0; i < count; ++i) {
            p.push_back(0);
            p.push_back(static_cast<char>(i));
            p.push_back(0);
        }
        putLE32(p, static_cast<std::uint32_t>(x));
        putLE32(p, static_cast<std::uint32_t>(lo));
        putLE32(p, static_cast<std::uint32_t>(z));
        send(p);
        break;
    }
    case kNetworkStackLatency: { // answer the ping the server waits for
        if (r.i + 9 > data.size()) break;
        std::string ts = data.substr(r.i, 8);
        bool        needs = data[r.i + 8] != 0;
        if (!needs) break;
        std::string p;
        putVarUInt(p, kNetworkStackLatency);
        p += ts;
        p.push_back(0);
        send(p);
        break;
    }
    case 70: { // ChunkRadiusUpdated: the radius BDS really gives (Beous lifts the view-distance limit for cameras, up to 64)
        grantedRadius = static_cast<int>(r.sv());
        if (askedRadius == chunkRadius && grantedRadius < chunkRadius && mLog)
            mLog(mName + ": asked for view distance " + std::to_string(chunkRadius) + " but BDS allows only " + std::to_string(grantedRadius)
                 + " (use smaller cells)");
        break;
    }
    case kDisconnect:
        mClosed = true;
        if (mLog) mLog(mName + ": disconnected");
        break;
    default:
        break;
    }
}

} // namespace beous
