import java.io.*;
import com.google.gson.JsonParser;
import net.minecraft.network.codec.ByteBufCodecs;
import net.minecraft.network.FriendlyByteBuf;
import java.util.*;
import java.util.zip.*;
import io.netty.buffer.Unpooled;
import net.minecraft.SharedConstants;
import net.minecraft.server.Bootstrap;
import net.minecraft.core.RegistryAccess;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.core.registries.Registries;
import net.minecraft.network.RegistryFriendlyByteBuf;
import net.minecraft.network.protocol.game.*;
import net.minecraft.world.level.chunk.PalettedContainerFactory;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.resources.RegistryDataLoader;
import net.minecraft.server.packs.PackType;
import net.minecraft.server.packs.resources.MultiPackResourceManager;
import net.minecraft.server.packs.repository.ServerPacksSource;

// Development-only integration check against an extracted vanilla 26.3 server classpath.
public class CheckPackets {
    static int var(DataInputStream in) throws IOException {
        int n = 0;
        for (int shift=0; shift<=28; shift+=7) {
            int b = in.readUnsignedByte();
            n |= (b & 127) << shift;
            if (b < 128) return n;
        }
        throw new IOException("invalid VarInt");
    }
    static void checkAction(int kind, byte[] body) throws IOException {
        var buf=new FriendlyByteBuf(Unpooled.wrappedBuffer(body));
        if (kind==2) {
            var uuid=buf.readUUID();
            for (int i=0;i<3;i++) if (!Double.isFinite(buf.readDouble())) throw new IOException("camera position");
            for (int i=0;i<3;i++) if (!Float.isFinite(buf.readFloat())) throw new IOException("camera angle");
            for (int i=0;i<3;i++) if (!Double.isFinite(buf.readDouble())) throw new IOException("velocity");
            var profile=ByteBufCodecs.GAME_PROFILE.decode(buf);
            if (!profile.id().equals(uuid) || buf.readVarInt()>3) throw new IOException("camera profile");
        } else if (kind==4) {
            int dims=buf.readVarInt();
            if (dims!=1) throw new IOException("movement dimension count");
            buf.readResourceKey(Registries.DIMENSION);
            int actors=buf.readVarInt();
            if (actors<1 || actors>100000) throw new IOException("movement batch");
            for (int j=0;j<actors;j++) {
                if (buf.readVarInt()<1) throw new IOException("entity ID");
                for (int i=0;i<3;i++) if (!Double.isFinite(buf.readDouble())) throw new IOException("entity position");
                for (int i=0;i<3;i++) if (!Float.isFinite(buf.readFloat())) throw new IOException("entity angle");
                if (buf.readUnsignedByte()>1) throw new IOException("ground flag");
            }
        } else if (kind!=3) throw new IOException("unexpected action");
        if (buf.isReadable()) throw new IOException("trailing action data");
    }
    static void checkLighting(BitSet mask,BitSet empty,List<byte[]> layers,int sections) throws IOException {
        if (mask.intersects(empty) || mask.cardinality()!=layers.size() ||
            mask.length()>sections+2 || empty.length()>sections+2 ||
            mask.cardinality()+empty.cardinality()!=sections+2)
            throw new IOException("invalid light mask");
        for(byte[] layer:layers) if(layer.length!=2048) throw new IOException("bad light array");
    }
    public static void main(String[] args) throws Exception {
        SharedConstants.tryDetectVersion();
        Bootstrap.bootStrap();
        var builtin = RegistryAccess.fromRegistryOfRegistries(BuiltInRegistries.REGISTRY);
        try (var resources = new MultiPackResourceManager(PackType.SERVER_DATA,
                List.of(ServerPacksSource.createVanillaPackSource().fullResources()))) {
            var world = RegistryDataLoader.load(resources, net.minecraft.tags.TagLoader.buildUpdatedLookups(builtin, net.minecraft.tags.TagLoader.loadTagsForExistingRegistries(resources,builtin)),
                    RegistryDataLoader.WORLD_REGISTRIES, Runnable::run).join();
            if (args.length==2 && args[0].equals("--biomes")) {
                var biomes=world.lookupOrThrow(Registries.BIOME);
                var names=new StringBuilder();
                biomes.forEach(b -> names.append(biomes.getId(b)).append(" ").append(biomes.getKey(b).getPath()).append("\n"));
                java.nio.file.Files.writeString(java.nio.file.Path.of(args[1]),names);
                return;
            }
            if (args.length==2 && args[0].equals("--paintings")) {
                var paintings=world.lookupOrThrow(Registries.PAINTING_VARIANT);
                var rows=new StringBuilder();
                paintings.forEach(p -> rows.append(paintings.getKey(p).getPath()).append(" ").append(p.width()).append(" ").append(p.height()).append("\n"));
                java.nio.file.Files.writeString(java.nio.file.Path.of(args[1]),rows);
                return;
            }
            var dims = world.lookupOrThrow(Registries.DIMENSION_TYPE);
            dims.forEach(d -> System.out.println(dims.getId(d) + " " + dims.getKey(d)));
            var all=new RegistryAccess.ImmutableRegistryAccess(java.util.stream.Stream.concat(builtin.registries(),world.registries()));
            BuiltInRegistries.DATA_COMPONENT_INITIALIZERS.build(all).forEach(c->c.apply());
            var codec = GameProtocols.CLIENTBOUND_TEMPLATE.bind(RegistryFriendlyByteBuf.decorator(all)).codec();
            for (String path : args) try (var zip = new ZipFile(path)) {
                var meta=JsonParser.parseReader(new InputStreamReader(zip.getInputStream(zip.getEntry("metadata.json")),
                        java.nio.charset.StandardCharsets.UTF_8)).getAsJsonObject();
                UUID.fromString(meta.get("uuid").getAsString());
                if (meta.get("protocol_version").getAsInt()!=777) throw new IOException("protocol");
                int total=0, index=0;
                for (var entry:meta.getAsJsonObject("chunks").entrySet()) {
                String key=entry.getKey();
                if (!key.equals("c"+index+".flashback") ||
                        entry.getValue().getAsJsonObject().get("forcePlaySnapshot").getAsBoolean()!=(index==0))
                    throw new IOException("invalid seek order");
                index++;
                try (var in = new DataInputStream(new BufferedInputStream(zip.getInputStream(zip.getEntry(key))))) {
                if (in.readInt()!=0xd780e884) throw new IOException("magic");
                int names = var(in);
                String[] labels={"configuration_packet","game_packet","create_local_player","next_tick","move_entities"};
                if (names!=labels.length) throw new IOException("name count");
                for (String label:labels) {
                    int n=var(in);
                    if (n<0 || n>128 || !new String(in.readNBytes(n),java.nio.charset.StandardCharsets.UTF_8)
                            .equals("flashback:action/"+label)) throw new IOException("action name");
                }
                int snapshot = in.readInt();
                var factory=PalettedContainerFactory.create(world);
                int pending=snapshot, cameras=0, moves=0;
                Set<String> seenBiomes=new TreeSet<>();
                int packets=0, ticks=0, sections=0, height=0, bottom=0, entities=0;
                for (int kind; (kind=in.read())!=-1;) {
                    int len=in.readInt();
                    if (len<0 || len>67108864) throw new IOException("bad length");
                    byte[] body=new byte[len];
                    in.readFully(body);
                    if (kind==3) ticks++;
                    if (pending>0) {
                        pending-=5+len;
                        if (pending<0 || kind==3) throw new IOException("snapshot boundary");
                    }
                    if (kind!=1) {
                        checkAction(kind,body);
                        if (kind==2) cameras++;
                        if (kind==4) moves++;
                        continue;
                    }
                    var buf=Unpooled.wrappedBuffer(body);
                    var pkt=codec.decode(buf);
                    packets++;
                    var spawn=pkt instanceof ClientboundLoginPacket login ? login.commonPlayerSpawnInfo()
                            : pkt instanceof ClientboundRespawnPacket respawn ? respawn.commonPlayerSpawnInfo() : null;
                    if (spawn!=null) {
                        height=spawn.dimensionType().value().height()/16;
                        bottom=spawn.dimensionType().value().minY();
                    }
                    if (pkt instanceof ClientboundLevelChunkWithLightPacket chunk) {
                        var light=chunk.lightData();
                        checkLighting(light.skyYMask(), light.emptySkyYMask(), light.skyUpdates(), height);
                        checkLighting(light.blockYMask(), light.emptyBlockYMask(), light.blockUpdates(), height);
                        var heights=chunk.chunkData().getHeightmaps();
                        if(heights.size()!=3) throw new IOException("missing heightmap");
                        for(var pair:heights.entrySet()) if(!pair.getKey().sendToClient()||pair.getValue().length!=37) throw new IOException("invalid heightmap");
                        // Java draws a block entity only if the packet lists it.
                        var listed=new HashMap<net.minecraft.core.BlockPos,net.minecraft.world.level.block.entity.BlockEntityType<?>>();
                        chunk.chunkData().forEachBlockEntityTag(chunk.x(),chunk.z(),
                                (pos,type,tag)->listed.put(pos.immutable(),type));
                        entities+=listed.size();
                        var data=chunk.chunkData().getReadBuffer();
                        for (int i=0;i<height;i++) {
                            var section=new LevelChunkSection(factory);
                            section.read(data);
                            section.getBiomes().getAll(b->seenBiomes.add(b.unwrapKey().orElseThrow().identifier().getPath()));
                            sections++;
                            if (!section.maybeHas(s->s.hasBlockEntity())) continue;
                            for (int j=0;j<4096;j++) {
                                var state=section.getBlockState(j&15,j>>8,j>>4&15);
                                if (!state.hasBlockEntity() || state.is(net.minecraft.world.level.block.Blocks.MOVING_PISTON)) continue;
                                var at=new net.minecraft.core.BlockPos(chunk.x()*16+(j&15),bottom+i*16+(j>>8),chunk.z()*16+(j>>4&15));
                                var type=listed.remove(at);
                                if (type==null || !type.isValid(state)) throw new IOException("block entity of "+state+" at "+at+": "+type);
                            }
                        }
                        if (data.isReadable()) throw new IOException("trailing section data");
                        if (!listed.isEmpty()) throw new IOException("block entities without a block: "+listed);
                    }
                    if (buf.isReadable()) throw new IOException(pkt.type()+" trailing bytes "+buf.readableBytes());
                }
                if (pending!=0 || cameras!=1 || ticks<1 ||
                        ticks!=entry.getValue().getAsJsonObject().get("duration").getAsInt())
                    throw new IOException("timeline metadata");
                System.out.println("Biomes "+seenBiomes);
                total+=ticks;
                System.out.println(path+" "+key+" "+moves+" moves, "+" "+packets+" packets, "+ticks+" ticks, "+sections+" sections, "+entities+" block entities, snapshot "+snapshot);
                }
                }
                if (index==0 || total!=meta.get("total_ticks").getAsInt()) throw new IOException("total duration");
            }
        }
    }
}






