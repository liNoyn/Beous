import net.minecraft.SharedConstants;
import net.minecraft.server.Bootstrap;
import net.minecraft.core.registries.BuiltInRegistries;
import java.nio.file.*;
public class DumpEntities {
    public static void main(String[] args) throws Exception {
        SharedConstants.tryDetectVersion();
        Bootstrap.bootStrap();
        var types=BuiltInRegistries.ENTITY_TYPE;
        var text=new StringBuilder();
        for (var type:types) {
            text.append(types.getId(type)).append(' ').append(types.getKey(type)).append('\n');
        }
        Files.writeString(Path.of(args[0]),text);
        var items=BuiltInRegistries.ITEM;
        text.setLength(0);
        for (var item:items) {
            text.append(items.getId(item)).append(" ").append(items.getKey(item)).append("\n");
        }
        Files.writeString(Path.of(args[1]),text);
    }
}

