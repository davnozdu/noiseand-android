import android.content.Context;
import android.media.AudioManager;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.telecom.TelecomManager;
import java.io.*;

final class CallWatcher {
    static final File ENABLED=new File("/data/adb/noise-call/auto.enabled");
    static final File ALLOW=new File("/data/adb/noise-call/auto.live");
    final AudioManager am;
    final TelecomManager telecom;
    final Handler handler=new Handler(Looper.getMainLooper());
    final Runnable check=this::update;
    Process worker;
    boolean attempted;
    String current="";
    CallWatcher(Context ctx,AudioManager audio) {
        am=audio;
        telecom=ctx.getSystemService(TelecomManager.class);
    }
    boolean emergency() throws Exception {
        return (boolean)TelecomManager.class.getMethod("isInEmergencyCall").invoke(telecom);
    }
    // Read only the current call list. Do not retain phone numbers or call history.
    static String active() throws Exception {
        Process p=new ProcessBuilder("/system/bin/dumpsys","-t","2","telecom").start();
        try(BufferedReader r=new BufferedReader(new InputStreamReader(p.getInputStream()))) {
            return connectedId(r);
        } finally {p.destroy();}
    }
    static String connectedId(BufferedReader r) throws IOException {
            boolean calls=false;
            String id="";
            for(String line;(line=r.readLine())!=null;) {
                if(line.trim().equals("mCalls:")) {calls=true;continue;}
                if(!calls) continue;
                if(line.trim().equals("mCallAudioManager:")) return id;
                if(!line.trim().startsWith("[Call id=")) continue;
                if(!id.isEmpty() || !line.contains("state=ACTIVE,") ||
                   !line.contains("tpac=ComponentInfo{com.android.phone/") ||
                   line.contains("isSatelliteCall=true") || line.contains("voip=true")) return "";
                id=line.substring(line.indexOf("id=")+3,line.indexOf(','));
            }
            return "";
    }
    void start() throws Exception {
        CallProbe.require("CPH2745".equals(Build.MODEL),"Unsupported phone");
        System.out.println("Listener ready emergency="+emergency()+" connected="+!active().isEmpty());
        am.addOnModeChangedListener(handler::post,mode->{
            if(mode!=AudioManager.MODE_IN_CALL) {ALLOW.delete();CallProbe.YIELD.delete();attempted=false;current="";}
            handler.removeCallbacks(check);
            handler.post(check);
        });
        update();
        Looper.loop();
    }
    void update() {
        handler.removeCallbacks(check);
        try {
            if(am.getMode()!=AudioManager.MODE_IN_CALL) {
                ALLOW.delete();CallProbe.YIELD.delete();attempted=false;current="";
                return;
            }
            handler.postDelayed(check,worker!=null && worker.isAlive()?5000:1000);
            // The answering machine owns incall-music while it plays a greeting.
            if(!ENABLED.isFile() || CallProbe.YIELD.exists() || am.isMicrophoneMute() || emergency()) {
                ALLOW.delete();attempted=false;
                return;
            }
            if(attempted && worker!=null && !worker.isAlive()) {
                if(worker.exitValue()==10) attempted=false;
                else {handler.removeCallbacks(check);return;}
            }
            String id=active();
            if(!id.equals(current)) {
                ALLOW.delete();current=id;attempted=false;
            }
            if(id.isEmpty() || attempted || (worker!=null && worker.isAlive())) return;
            if(!CallProbe.live(am) || !ENABLED.isFile() || emergency()) return;
            ALLOW.createNewFile();
            worker=new ProcessBuilder("/system/bin/sh","/data/adb/noise-call/run.sh","auto")
                .redirectOutput(new File("/dev/null")).redirectErrorStream(true).start();
            attempted=true;
        } catch(Exception e) {
            ALLOW.delete();
            System.err.println("Watcher: "+e.getClass().getSimpleName());
        }
    }
}
