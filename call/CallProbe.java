import android.content.Context;
import android.media.*;
import android.media.audiofx.AcousticEchoCanceler;
import android.os.Looper;
import android.os.SystemClock;

public class CallProbe {
    public static void main(String[] args) throws Exception {
        try { run(args); }
        catch (Throwable t) { t.printStackTrace(); System.exit(automatic && "Call ended or muted".equals(t.getMessage())?10:1); }
        System.exit(0);
    }

    static native float[] embedding(short[] pcm);
    private static native long filter(short[] pcm);

    static boolean automatic;
    static volatile long heartbeat;
    static void watchdog() {
        heartbeat=SystemClock.elapsedRealtime();
        Thread thread=new Thread(()->{
            while(true) {
                SystemClock.sleep(500);
                if(SystemClock.elapsedRealtime()-heartbeat>3000) {
                    // run.sh resets Oplus TX from a separate process on exit.
                    Runtime.getRuntime().halt(12);
                }
            }
        },"TxWatchdog");
        thread.setDaemon(true);
        thread.start();
    }
    static void run(String[] args) throws Exception {
        Looper.prepareMainLooper();
        Class<?> at = Class.forName("android.app.ActivityThread");
        Object thread = at.getMethod("systemMain").invoke(null);
        Context ctx = (Context) at.getMethod("getSystemContext").invoke(thread);
        AudioManager am = ctx.getSystemService(AudioManager.class);
        if(args.length>0 && args[0].equals("watch")) {
            new CallWatcher(ctx,am).start();
            return;
        }
        automatic=args.length>0 && args[0].equals("auto");
        if(automatic) {
            CallProbe.require(CallWatcher.ENABLED.exists() && CallWatcher.ALLOW.exists(),"Disabled");
            args[0]=Voice.FILE.isFile() && new java.io.File("/data/adb/noise-call/global.enabled").exists()?"personal":"bridge";
        }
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
        if (args[0].matches("bridge|personal")) denoise(ctx,am,args[0].equals("personal")?new Voice():null);
        else test(ctx,am,tx,args[0]);
    }

    static final String MODE = "voice_translation_mode=";
    static final java.io.File YIELD = new java.io.File("/data/adb/noise-call/yield");
    static final String MUSIC = "/data/local/tmp/.noiseand_pal_music";

    static final int[] BT={AudioDeviceInfo.TYPE_BLUETOOTH_SCO,AudioDeviceInfo.TYPE_BLE_HEADSET};
    static boolean bluetooth(AudioDeviceInfo d) {
        return d!=null && (d.getType()==BT[0] || d.getType()==BT[1]);
    }
    // The call's input follows its communication device. A Bluetooth call needs the
    // headset microphone, never the phone's own (that would send a distant, roomy voice).
    static AudioDeviceInfo callInput(AudioManager am) {
        AudioDeviceInfo comm=am.getCommunicationDevice();
        if(!bluetooth(comm)) return null;
        for(AudioDeviceInfo d:am.getDevices(AudioManager.GET_DEVICES_INPUTS))
            if(d.getType()==comm.getType() && d.getAddress().equals(comm.getAddress())) return d;
        return null;
    }
    // The earpiece leaks into the built-in mic, so that route needs echo cancellation. Headsets
    // have no such path. Loudspeaker calls always stay on the stock voice path.
    static boolean usable(AudioManager am,AudioRecord rec,boolean cancelled) {
        AudioDeviceInfo in=rec.getRoutedDevice(), comm=am.getCommunicationDevice();
        return in!=null && allowed(in.getType(),comm==null?-1:comm.getType(),am.isSpeakerphoneOn(),cancelled);
    }
    static boolean allowed(int in,int comm,boolean speaker,boolean cancelled) {
        if(speaker || comm==AudioDeviceInfo.TYPE_BUILTIN_SPEAKER) return false;
        if(comm==BT[0] || comm==BT[1]) return in==comm;
        if(in==AudioDeviceInfo.TYPE_BUILTIN_MIC) return cancelled;
        return in==AudioDeviceInfo.TYPE_WIRED_HEADSET || in==AudioDeviceInfo.TYPE_USB_HEADSET;
    }
    static AcousticEchoCanceler canceller(AudioRecord rec) {
        AcousticEchoCanceler aec=null;
        try {
            aec=AcousticEchoCanceler.create(rec.getAudioSessionId());
            if(aec!=null) {
                aec.setEnabled(true);
                if(aec.getEnabled()) return aec;
            }
        } catch(RuntimeException e) {System.out.println("aec failed: "+e);}
        if(aec!=null) aec.release();
        return null;
    }

    // Measured on CPH2745 (21.12.2026): during a cellular call a separate MIC capture keeps
    // the raw voice, voice_translation_mode=11 removes the direct voice from the uplink, and
    // PAL incall-music still reaches the far end. The incall-record tap is not used: it
    // carries incall-music back (feedback) and only one client can open it.
    static void denoise(Context ctx,AudioManager am,Voice voice) throws Exception {
        require("CPH2745".equals(android.os.Build.MODEL) &&
            "OPLUS_VOICE_TRANSLATION=true".equals(am.getParameters("OPLUS_VOICE_TRANSLATION")),"Unsupported phone");
        require(live(am),"Call ended or muted");
        require(!YIELD.exists(),"Line reserved");
        AudioRecord rec=null;
        AcousticEchoCanceler aec=null;
        Process music=null;
        java.io.OutputStream pipe=null;
        boolean armed=false;
        int blocks=0, quiet=0, lastLoud=-1000, inputPeak=0, outputPeak=0, delivered=0;
        int target=automatic?Integer.MAX_VALUE:300;
        byte[] bytes=new byte[1280];
        short[] pcm=new short[640];
        try {
            // VOICE_COMMUNICATION maps to PAL VOIP_TX, whose echo reference is the active output
            // device. Raw MIC has none and sent the far end its own voice back (22.12.2026).
            AudioDeviceInfo headset=callInput(am);
            rec=new AudioRecord.Builder().setContext(ctx)
                .setAudioSource(headset!=null?MediaRecorder.AudioSource.MIC:MediaRecorder.AudioSource.VOICE_COMMUNICATION)
                .setAudioFormat(new AudioFormat.Builder().setSampleRate(16000)
                    .setChannelMask(AudioFormat.CHANNEL_IN_MONO).setEncoding(AudioFormat.ENCODING_PCM_16BIT).build()).build();
            if(headset==null) aec=canceller(rec);
            System.out.println("source="+rec.getAudioSource()+" aec="+(aec!=null));
            if(headset!=null) System.out.println("bluetooth input="+headset.getType()+" preferred="+rec.setPreferredDevice(headset));
            rec.startRecording();
            require(rec.getRecordingState()==AudioRecord.RECORDSTATE_RECORDING,"Capture failed");
            music=new ProcessBuilder(MUSIC).redirectErrorStream(true)
                .redirectOutput(ProcessBuilder.Redirect.INHERIT).start();
            pipe=music.getOutputStream();
            if(automatic) watchdog();
            while(blocks<target) {
                heartbeat=SystemClock.elapsedRealtime();
                if(YIELD.exists()) throw new IllegalStateException("Call ended or muted");
                if(automatic && blocks%5==0 && (!CallWatcher.ALLOW.exists() || !CallWatcher.ENABLED.exists())) break;
                require(live(am),"Call ended or muted");
                int n=0;
                while(n<640) {
                    int k=rec.read(pcm,n,640-n);
                    require(k>0,"Capture failed");
                    n+=k;
                }
                long levels=filter(pcm);
                int raw=(int)(levels>>>32), clean=(int)levels;
                inputPeak=Math.max(inputPeak,raw);
                outputPeak=Math.max(outputPeak,clean);
                if(voice!=null) voice.apply(pcm);
                // A Bluetooth SCO capture can stay open yet deliver near-silence (peak 3), and
                // headsets with their own noise reduction also send near-zero in pauses. Arm
                // only after real input, then keep the line through pauses: switching modes
                // mid-call is audible. Only 30 s of near-silence (a dead capture; the built-in
                // mic's floor is far above 64) hands the line back.
                quiet=raw<64?quiet+1:0;
                if(raw>300) lastLoud=blocks;
                require(music.isAlive(),"TX helper stopped");
                boolean want=blocks>=12 && quiet<750 && usable(am,rec,aec!=null && aec.getEnabled()) && (armed || blocks-lastLoud<=25);
                if(want!=armed) {
                    if(want && !armed) require(ARMED.exists() || ARMED.createNewFile(),"Watchdog unavailable");
                    am.setParameters(MODE+(want?"11":"0"));
                    armed=want;
                    System.out.println("block="+blocks+" armed="+armed+" raw="+raw+" clean="+clean+
                        " mic="+rec.getRoutedDevice().getType()+" comm="+
                        (am.getCommunicationDevice()==null?-1:am.getCommunicationDevice().getType())+" speaker="+am.isSpeakerphoneOn());
                }
                if(armed && clean>100) delivered++;
                if(!armed) java.util.Arrays.fill(pcm,(short)0);
                for(int i=0;i<640;i++) {bytes[2*i]=(byte)pcm[i];bytes[2*i+1]=(byte)(pcm[i]>>8);}
                pipe.write(bytes);
                if(blocks%(automatic?125:25)==0)
                    System.out.println("block="+blocks+" raw="+raw+" clean="+clean+" armed="+armed);
                blocks++;
            }
            System.out.println("blocks="+blocks+" inputPeak="+inputPeak+" outputPeak="+outputPeak+" speechBlocks="+delivered);
            if(!automatic) require(inputPeak>0 && delivered>0,"No signal");
        } finally {
            try {
                if(armed || ARMED.exists()) {
                    am.setParameters(MODE+"0");
                    System.out.println("TX reset requested at block="+blocks);
                }
            } finally {
                if(pipe!=null) try {pipe.close();} catch(java.io.IOException ignored) {}
                if(music!=null && !music.waitFor(1,java.util.concurrent.TimeUnit.SECONDS)) music.destroyForcibly();
                if(aec!=null) aec.release();
                if(rec!=null) rec.release();
            }
        }
    }
    static final java.io.File ARMED = new java.io.File("/data/adb/noise-call/running/armed");

    static boolean live(AudioManager am) {
        return am.getMode()==AudioManager.MODE_IN_CALL && !am.isMicrophoneMute();
    }

    static void require(boolean ok, String message) {
        if (!ok) throw new IllegalStateException(message);
    }

    // Keep mute and call-end checks responsive even if the HAL stops consuming frames.
    static void transfer(AudioManager am,AudioRecord rec,AudioTrack track,short[] pcm) {
        long deadline=SystemClock.elapsedRealtime()+400;
        int offset=0;
        while(offset<pcm.length) {
            require(live(am),"Call ended or muted");
            int n=rec!=null ? rec.read(pcm,offset,pcm.length-offset,AudioRecord.READ_NON_BLOCKING)
                : track.write(pcm,offset,pcm.length-offset,AudioTrack.WRITE_NON_BLOCKING);
            require(n>=0,rec!=null?"Capture failed":"Playback failed");
            offset+=n;
            if(offset<pcm.length) {
                require(SystemClock.elapsedRealtime()<deadline,rec!=null?"Capture timeout":"Playback timeout");
                SystemClock.sleep(5);
            }
        }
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
        int blocks=0, input=0, output=0, delivered=0, sinceSwitch=0;
        TxGuard guard=new TxGuard();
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
            int target=automatic?Integer.MAX_VALUE:bridge?300:capture?100:50;
            if(automatic) watchdog();
            while (blocks<target) {
                if(automatic) heartbeat=SystemClock.elapsedRealtime();
                if(automatic && blocks%5==0 && (!CallWatcher.ALLOW.exists() || !CallWatcher.ENABLED.exists())) break;
                if (!offline) require(live(am),"Call ended or muted");
                if (capture) {
                    if(bridge) transfer(am,rec,null,pcm);
                    else require(rec.read(pcm,0,640)==640,"Short read");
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
                    int head=track.getPlaybackHeadPosition();
                    int action=guard.observe(blocks,peak,clean,head);
                    if (action!=0 || blocks%(automatic?125:5)==0)
                        System.out.println("block="+blocks+" raw="+peak+" clean="+clean+
                            " head="+head+" active="+guard.active+" action="+action);
                    if (action==1) {
                        if (!armed) require(ARMED.createNewFile(),"Watchdog unavailable");
                        armed=true;
                        delivered=0;
                        sinceSwitch=0;
                        am.setParameters(MODE+"11");
                    } else if (action<0) {
                        am.setParameters(MODE+"0");
                    }
                    if (!guard.active) java.util.Arrays.fill(pcm,(short)0);
                    else {
                        if(voice!=null) voice.apply(pcm);
                        if (++sinceSwitch>5 && clean>100) delivered++;
                    }
                }
                if (bridge) transfer(am,null,track,pcm);
                else if (playback) require(track.write(pcm,0,640)==640,"Short write");
                blocks++;
            }
            System.out.println("blocks="+blocks+" inputPeak="+input+" outputPeak="+output);
            if (capture || offline) require(input>0 && output>0,"No signal");
            if (bridge) {
                System.out.println("signalBlocksAfterSwitch="+delivered);
                require(guard.active && delivered>0,"No signal after TX switch");
            }
            if (playback) {
                int frames=track.getPlaybackHeadPosition();
                System.out.println("frames="+frames+" underruns="+track.getUnderrunCount());
                require(frames>0,"No playback");
            }
        } finally {
            try {
                if (armed) {
                    am.setParameters(MODE+"0");
                    System.out.println("TX reset requested at block="+blocks);
                }
            } finally {
                if (track!=null) track.release();
                if (rec!=null) rec.release();
            }
        }
    }
}
