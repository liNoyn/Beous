import net.minecraft.SharedConstants;
import net.minecraft.server.Bootstrap;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.world.level.block.Block;
import java.nio.file.*;
import java.io.*;
public class DumpSounds {
    public static void main(String[] args) throws Exception {
        SharedConstants.tryDetectVersion();
        Bootstrap.bootStrap();
        var base=net.minecraft.core.RegistryAccess.fromRegistryOfRegistries(BuiltInRegistries.REGISTRY);
        var pack=net.minecraft.server.packs.repository.ServerPacksSource.createVanillaPackSource();
        net.minecraft.tags.TagLoader.loadTagsForExistingRegistries(new net.minecraft.server.packs.resources.MultiPackResourceManager(net.minecraft.server.packs.PackType.SERVER_DATA, java.util.List.of(pack.fullResources())),base).forEach(t->t.apply());
        var sounds=BuiltInRegistries.SOUND_EVENT;
        var text=new StringBuilder();
        for (var sound:sounds) {
            text.append(sounds.getId(sound)).append(' ').append(sounds.getKey(sound).getPath()).append('\n');
        }
        Files.writeString(Path.of(args[0],"sounds.txt"),text);
        try (var light=new DataOutputStream(new BufferedOutputStream(Files.newOutputStream(Path.of(args[0],"light.bin"))));
             var out=new DataOutputStream(new BufferedOutputStream(Files.newOutputStream(Path.of(args[0],"sounds.bin"))))) {
            var ids=Block.BLOCK_STATE_REGISTRY;
            for (int i=0;i<ids.size();i++) {
                var state=ids.byId(i);
                int damping=state.getLightDampening();
                if (damping<0 || damping>15) throw new IllegalStateException("damping "+damping);
                light.writeByte((damping<<4)|state.getLightEmission());
                int flags=state.propagatesSkylightDown()?1:0;
                for (var type:net.minecraft.world.level.levelgen.Heightmap.Types.values()) {
                    if (type.sendToClient() && type.isOpaque().test(state)) flags|=2<<type.ordinal();
                    if (i==0 && type.sendToClient()) System.out.println(type+" "+type.ordinal());
                }
                light.writeByte(flags);
                var s=state.getSoundType();
                for (var sound: java.util.List.of(s.getHitSound(),s.getPlaceSound(),s.getFallSound(),s.getStepSound()))
                    out.writeShort(sounds.getId(sound));
            }
        }
    }
}




