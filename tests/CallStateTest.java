import java.io.*;
import java.nio.file.*;
public class CallStateTest {
    static boolean connected(String dump) throws Exception {
        return !CallWatcher.connectedId(new BufferedReader(new StringReader(dump))).isEmpty();
    }
    public static void main(String[] args) throws Exception {
        String sample=Files.readString(Path.of(args[0]));
        assert connected(sample);
        for(String state:new String[]{"DIALING","CONNECTING","RINGING","ON_HOLD","DISCONNECTED"})
            assert !connected(sample.replace("state=ACTIVE","state="+state));
        assert !connected(sample.replace("voip=false","voip=true"));
        assert !connected(sample.replace("isSatelliteCall=false","isSatelliteCall=true"));
        assert !connected("  mCalls: \n  mCallAudioManager:\n");
    }
}
