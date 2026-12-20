import android.content.Context;
import android.media.*;
import android.os.Looper;
import android.os.SystemClock;

public class CallProbe {
    public static void main(String[] args) throws Exception {
        try { run(args); }
        catch (Throwable t) { t.printStackTrace(); System.exit(1); }
        System.exit(0);
    }

    static native float[] embedding(short[] pcm);
    private static native long filter(short[] pcm);

    static void run(String[] args) throws Exception {
        Looper.prepareMainLooper();
        Class<?> at = Class.forName("android.app.ActivityThread");
        Object thread = at.getMethod("systemMain").invoke(null);
        Context ctx = (Context) at.getMethod("getSystemContext").invoke(thread);
        AudioManager am = ctx.getSystemService(AudioManager.class);
        System.out.println("mode=" + am.getMode());
        for (String key : new String[]{"OPLUS_VOICE_TRANSLATION","get_block_vocal_prominence_status"})
            System.out.println(key+" -> "+am.getParameters(key));
        AudioDeviceInfo tx = null;
        for (AudioDeviceInfo d : am.getDevices(AudioManager.GET_DEVICES_OUTPUTS))
            if (d.getType() == AudioDeviceInfo.TYPE_TELEPHONY) tx = d;
        System.out.println("telephonyTx=" + (tx == null ? "missing" : tx.getId()));
        System.out.println("profile="+(Voice.FILE.length()==2048));
        if (args.length>0 && args[0].equals("files")) {Sample.list();return;}
        if (args.length>0 && args[0].equals("forget")) {
            require(!Voice.FILE.exists() || Voice.FILE.delete(),"Delete failed");
            return;
        }
        if (args.length == 0 || args[0].equals("status")) return;
        if (args[0].equals("reset")) {
            am.setParameters(MODE+"0");
            return;
        }
        require(args[0].matches("record|import|checkfile|personal|fixture|selftest|offline|silent|bridge|uplink"),"Invalid command");
        if (args[0].matches("silent|uplink|bridge|personal")) require(live(am),"No unmuted cellular call");
        short[] pcm = new short[640];
        if (!"silent".equals(args[0])) {
            System.load("/data/adb/noise-call/libnoise-call.so");
            if (args[0].equals("fixture")) {
                // Binary stdin/stdout only after the marker. Never open the microphone.
                System.out.println("PCM16_BEGIN");
                System.out.flush();
                byte[] bytes = new byte[1280];
                java.nio.ShortBuffer frame = java.nio.ByteBuffer.wrap(bytes)
                    .order(java.nio.ByteOrder.LITTLE_ENDIAN).asShortBuffer();
                java.io.DataInputStream input = new java.io.DataInputStream(System.in);
                for (int i=0;i<200;i++) {
                    input.readFully(bytes);
                    frame.rewind();
                    frame.get(pcm);
                    filter(pcm);
                    frame.rewind();
                    frame.put(pcm);
                    System.out.write(bytes,0,bytes.length);
                }
                System.out.flush();
                return;
            }
            filter(pcm);
        }
        if (args[0].matches("record|import|checkfile")) {
            require(am.getMode()==AudioManager.MODE_NORMAL,"Finish the call first");
            short[] data=args[0].equals("record")?Sample.record(ctx):new Sample().read(args[1]);
            Voice.enroll(data,!args[0].equals("checkfile"));
            return;
        }
        if ("selftest".equals(args[0])) {
            long start = SystemClock.elapsedRealtime();
            int peak = 0;
            for (int i=0; i<50; i++) {
                for (int j=0; j<640; j++) pcm[j]=(short)(12000*Math.sin(j*Math.PI/40));
                filter(pcm);
                for (short v: pcm) peak=Math.max(peak,Math.abs(v));
            }
            System.out.println("processedMs=2000 elapsedMs="+(SystemClock.elapsedRealtime()-start)+" peak="+peak);
            if (peak==0) throw new IllegalStateException("Zero output");
            return;
        }
        test(ctx,am,tx,args[0]);
    }

    static final String MODE = "voice_translation_mode=";
    static final java.io.File ARMED = new java.io.File("/data/adb/noise-call/running/armed");

    static boolean live(AudioManager am) {
        return am.getMode()==AudioManager.MODE_IN_CALL && !am.isMicrophoneMute();
    }

    static void require(boolean ok, String message) {
        if (!ok) throw new IllegalStateException(message);
    }

    static void test(Context ctx, AudioManager am, AudioDeviceInfo tx, String cmd) throws Exception {
        boolean offline = cmd.equals("offline");
        Voice voice=cmd.equals("personal")?new Voice():null;
        boolean bridge = cmd.equals("bridge") || voice!=null;
        boolean capture = bridge || cmd.equals("uplink");
        boolean playback = !cmd.equals("uplink");
        require(offline || live(am), "No unmuted cellular call");
        if (bridge) {
            require("CPH2745".equals(android.os.Build.MODEL) &&
                "OPLUS_VOICE_TRANSLATION=true".equals(am.getParameters("OPLUS_VOICE_TRANSLATION")),
                "Unsupported phone");
        }
        short[] pcm = new short[640];
        AudioTrack track = null;
        AudioRecord rec = null;
        boolean armed = false;
        int blocks=0, input=0, output=0, quiet=0;
        try {
            if (playback) {
                track = new AudioTrack.Builder().setContext(ctx)
                    .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA).build())
                    .setAudioFormat(new AudioFormat.Builder().setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                        .setSampleRate(16000).setChannelMask(AudioFormat.CHANNEL_OUT_MONO).build()).build();
                if (offline) require(track.setVolume(0)==AudioTrack.SUCCESS,"Volume");
                else require(tx!=null && track.setPreferredDevice(tx),"TX rejected");
                track.play();
                for (int i=0;i<8;i++) require(track.write(pcm,0,640)==640,"Prime failed");
                AudioDeviceInfo route=track.getRoutedDevice();
                require(route!=null && (offline ? route.getType()!=AudioDeviceInfo.TYPE_TELEPHONY :
                    route.getId()==tx.getId()),"Wrong output");
                System.out.println("route="+route.getId()+" type="+route.getType());
            }
            if (capture) {
                rec = new AudioRecord.Builder().setContext(ctx)
                    .setAudioSource(MediaRecorder.AudioSource.VOICE_UPLINK)
                    .setAudioFormat(new AudioFormat.Builder().setSampleRate(16000)
                        .setChannelMask(AudioFormat.CHANNEL_IN_MONO).setEncoding(AudioFormat.ENCODING_PCM_16BIT).build()).build();
                rec.startRecording();
                require(rec.getRecordingState()==AudioRecord.RECORDSTATE_RECORDING,"Capture failed");
            }
            int target=bridge?300:capture?100:50;
            while (blocks<target) {
                if (!offline) require(live(am),"Call ended or muted");
                if (capture) {
                    require(rec.read(pcm,0,640)==640,"Short read");
                    AudioDeviceInfo src=rec.getRoutedDevice();
                    require(src!=null && src.getType()==AudioDeviceInfo.TYPE_TELEPHONY,"Wrong input");
                } else if (offline) {
                    for (int j=0;j<640;j++) pcm[j]=(short)(12000*Math.sin(j*Math.PI/40));
                }
                long levels=(capture || offline)?filter(pcm):0;
                int peak=(int)(levels>>>32), clean=(int)levels;
                input=Math.max(input,peak);
                output=Math.max(output,clean);
                if (bridge) {
                    require(live(am),"Call ended or muted");
                    AudioDeviceInfo route=track.getRoutedDevice();
                    require(route!=null && route.getId()==tx.getId(),"TX changed");
                    if (!armed && blocks>=24 && clean>100 && peak>100) {
                        require(ARMED.createNewFile(),"Watchdog unavailable");
                        armed=true;
                        am.setParameters(MODE+"11");
                        System.out.println("Requested TX replacement");
                    }
                    if (!armed) java.util.Arrays.fill(pcm,(short)0);
                    else {
                        if(voice!=null) voice.apply(pcm);
                        quiet=(peak<2 || clean==0)?quiet+1:0;
                        require(quiet<25,"Silent path");
                    }
                }
                if (playback) require(track.write(pcm,0,640)==640,"Short write");
                blocks++;
            }
            System.out.println("blocks="+blocks+" inputPeak="+input+" outputPeak="+output);
            if (capture || offline) require(input>0 && output>0,"No signal");
            if (bridge) require(armed,"No usable uplink");
            if (playback) {
                int frames=track.getPlaybackHeadPosition();
                System.out.println("frames="+frames+" underruns="+track.getUnderrunCount());
                require(frames>0,"No playback");
            }
        } finally {
            try {
                if (armed) am.setParameters(MODE+"0");
            } finally {
                if (track!=null) track.release();
                if (rec!=null) rec.release();
            }
        }
    }
}
