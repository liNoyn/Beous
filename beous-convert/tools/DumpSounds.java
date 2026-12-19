import net.minecraft.SharedConstants;
import net.minecraft.server.Bootstrap;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.sounds.SoundEvents;
import net.minecraft.world.level.block.*;
import net.minecraft.world.level.block.state.properties.*;
import java.nio.file.*;
import java.io.*;
public class DumpSounds {
    static net.minecraft.sounds.SoundEvent[] moving(Block block) throws Exception {
        return switch (block) {
            case DoorBlock b -> new net.minecraft.sounds.SoundEvent[]{b.type().doorOpen(),b.type().doorClose()};
            case TrapDoorBlock b -> { var t=(BlockSetType)type(b,TrapDoorBlock.class); yield new net.minecraft.sounds.SoundEvent[]{t.trapdoorOpen(),t.trapdoorClose()}; }
            case FenceGateBlock b -> { var t=(WoodType)type(b,FenceGateBlock.class); yield new net.minecraft.sounds.SoundEvent[]{t.fenceGateOpen(),t.fenceGateClose()}; }
            case ButtonBlock b -> { var t=(BlockSetType)type(b,ButtonBlock.class); yield new net.minecraft.sounds.SoundEvent[]{t.buttonClickOn(),t.buttonClickOff()}; }
            case BasePressurePlateBlock b -> { var t=(BlockSetType)type(b,BasePressurePlateBlock.class); yield new net.minecraft.sounds.SoundEvent[]{t.pressurePlateClickOn(),t.pressurePlateClickOff()}; }
            case LeverBlock b -> new net.minecraft.sounds.SoundEvent[]{SoundEvents.LEVER_CLICK,SoundEvents.LEVER_CLICK};
            case ChestBlock b -> new net.minecraft.sounds.SoundEvent[]{b.getOpenChestSound(),b.getCloseChestSound()};
            default -> null;
        };
    }
    static Object type(Block block, Class<?> owner) throws Exception {
        var field=owner.getDeclaredField("type");
        field.setAccessible(true);
        return field.get(block);
    }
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
        // Blocks that open, are pressed or answer a block event: first state, last state, block,
        // the sounds of opening and closing or 0 0, 1 for a door.
        var moving=new StringBuilder();
        for (var block:BuiltInRegistries.BLOCK) {
            var pair=moving(block);
            if (pair==null && !(block instanceof ShulkerBoxBlock || block instanceof EnderChestBlock)) continue;
            var states=block.getStateDefinition().getPossibleStates();
            moving.append(Block.getId(states.getFirst())).append(' ').append(Block.getId(states.getLast()));
            moving.append(' ').append(BuiltInRegistries.BLOCK.getId(block));
            if (pair==null) moving.append(" 0 0");
            else for (var sound:pair) moving.append(' ').append(sounds.getId(sound));
            moving.append(block instanceof DoorBlock?" 1\n":" 0\n");
        }
        Files.writeString(Path.of(args[0],"moving.txt"),moving);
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




