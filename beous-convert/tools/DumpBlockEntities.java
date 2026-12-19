import net.minecraft.SharedConstants;
import net.minecraft.core.BlockPos;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.nbt.CompoundTag;
import net.minecraft.server.Bootstrap;
import net.minecraft.util.ProblemReporter;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.storage.TagValueInput;
import java.nio.file.*;
import java.util.*;

/** One byte per block state: 1 + the type of its block entity, 0 for none. */
public class DumpBlockEntities {
    public static void main(String[] args) throws Exception {
        SharedConstants.tryDetectVersion();
        Bootstrap.bootStrap();
        var registries=net.minecraft.core.RegistryAccess.fromRegistryOfRegistries(BuiltInRegistries.REGISTRY);
        var out=new byte[65536];
        var seen=new TreeMap<String,Integer>();
        var failed=new TreeSet<String>();
        var tried=new HashSet<String>();
        var ids=Block.BLOCK_STATE_REGISTRY;
        for (int i=0;i<ids.size();i++) {
            var state=ids.byId(i);
            if (!state.hasBlockEntity()) continue;
            if (state.is(net.minecraft.world.level.block.Blocks.MOVING_PISTON)) continue; // needs its data
            var valid=BuiltInRegistries.BLOCK_ENTITY_TYPE.stream().filter(t->t.isValid(state)).toList();
            if (valid.size()!=1) throw new IllegalStateException(state+" "+valid);
            var name=BuiltInRegistries.BLOCK_ENTITY_TYPE.getKey(valid.get(0)).getPath();
            // The converter sends them without data: that has to load.
            if (tried.add(name)) try {
                valid.get(0).create(BlockPos.ZERO,state).loadWithComponents(TagValueInput.create(ProblemReporter.DISCARDING,registries,new CompoundTag()));
            } catch (Throwable e) {
                failed.add(name+": "+e);
            }
            int type=BuiltInRegistries.BLOCK_ENTITY_TYPE.getId(valid.get(0));
            if (type>=255) throw new IllegalStateException(name+" "+type);
            out[i]=(byte)(type+1);
            seen.merge(name+"="+type,1,Integer::sum);
        }
        Files.write(Path.of(args[0],"block_entities.bin"),out);
        System.out.println(seen);
        System.out.println("cannot be tried without data: "+failed);
    }
}
