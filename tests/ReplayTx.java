import android.content.Context;
import android.media.*;
import java.io.*;
import java.nio.*;
import java.lang.reflect.Method;
import java.util.Arrays;

// Run as a separate DEX with the installed classes.dex first on CLASSPATH.
// Only synthetic stdin is accepted. Never set a telephone route or HAL mode.
public class ReplayTx {
    public static void main(String[] args) {
        try { replay(); System.exit(0); }
        catch(Throwable e) { e.printStackTrace(); System.exit(1); }
    }
    static void replay() throws Exception {
        android.os.Looper.prepareMainLooper();
        Class<?> at=Class.forName("android.app.ActivityThread");
        Context ctx=(Context)at.getMethod("getSystemContext").invoke(at.getMethod("systemMain").invoke(null));
        AudioManager am=ctx.getSystemService(AudioManager.class);
        CallProbe.require(am.getMode()==AudioManager.MODE_NORMAL,"Busy");
        System.load("/data/adb/noise-call/libnoise-call.so");
        Method filter=CallProbe.class.getDeclaredMethod("filter",short[].class);
        filter.setAccessible(true);
        Voice voice=new Voice();
        TxGuard guard=new TxGuard();
        byte[] data=new byte[256000];
        new DataInputStream(System.in).readFully(data);
        ShortBuffer src=ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN).asShortBuffer();
        short[] pcm=new short[640];
        filter.invoke(null,pcm);
        AudioTrack track=new AudioTrack.Builder().setContext(ctx)
            .setAudioFormat(new AudioFormat.Builder().setSampleRate(16000)
                .setEncoding(2).setChannelMask(AudioFormat.CHANNEL_OUT_MONO).build()).build();
        try {
            CallProbe.require(track.setVolume(0)==0,"Volume");
            track.play();
            for(int i=0;i<8;i++) track.write(pcm,0,640);
            int starts=0, drops=0, signal=0;
            for(int i=0;i<450;i++) {
                CallProbe.require(am.getMode()==AudioManager.MODE_NORMAL &&
                    track.getRoutedDevice().getType()!=AudioDeviceInfo.TYPE_TELEPHONY,"Route");
                src.position((i%150)*640);
                src.get(pcm);
                if(i>=70 && i<105) Arrays.fill(pcm,(short)8);
                if((i>=125 && i<155) || (i>=275 && i<305)) Arrays.fill(pcm,(short)0);
                long peaks=(Long)filter.invoke(null,pcm);
                int action=guard.observe(i,(int)(peaks>>>32),(int)peaks,track.getPlaybackHeadPosition());
                if(action!=0) System.out.println("block="+i+" action="+action);
                if(action==1) { starts++; signal=0; }
                if(action<0) { drops++; CallProbe.require(i==149 || i==299,"Unexpected fallback"); }
                if(guard.active) {
                    voice.apply(pcm);
                    for(short v:pcm) if(Math.abs(v)>100) {signal++;break;}
                } else Arrays.fill(pcm,(short)0);
                CallProbe.require(track.write(pcm,0,640)==640,"Write");
            }
            System.out.println("starts="+starts+" drops="+drops+" signal="+signal+" underruns="+track.getUnderrunCount());
            CallProbe.require(starts==3 && drops==2 && guard.active && signal>10,"Recovery failed");
        } finally {track.release();}
    }
}
