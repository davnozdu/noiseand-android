import java.io.*;
import java.util.Arrays;
import android.media.*;
import android.content.Context;

final class Voice {
    static final File FILE=new File("/data/adb/noise-call/profile.bin");
    static final int SIZE=512;
    static float dot(float[] a,float[] b) {
        float s=0;
        for(int i=0;i<SIZE;i++) s+=a[i]*b[i];
        return s;
    }
    static void enroll(short[] audio,boolean save) throws IOException {
        float[][] vectors=new float[8][];
        int count=0;
        for(int i=0;i<8;i++) {
            short[] segment=Arrays.copyOfRange(audio,i*32000,(i+1)*32000);
            long power=0;
            for(short v:segment) power+=(long)v*v;
            if(power>32000L*100*100) vectors[count++]=CallProbe.embedding(segment);
        }
        Arrays.fill(audio,(short)0);
        CallProbe.require(count>=3,"Too little speech");
        float[] center=new float[SIZE];
        int accepted=0;
        for(int i=0;i<count;i++) {
            float sum=0;
            for(int j=0;j<count;j++) if(i!=j) sum+=dot(vectors[i],vectors[j]);
            float score=sum/(count-1);
            System.out.printf("segment %d similarity %.3f%n",i,score);
            if(score<.20f) continue;
            for(int j=0;j<SIZE;j++) center[j]+=vectors[i][j];
            accepted++;
        }
        CallProbe.require(accepted>=3 && accepted*2>=count,"Inconsistent voice");
        float norm=(float)Math.sqrt(dot(center,center));
        if(!save) {
            if(FILE.isFile()) {
                Voice owner=new Voice();
                float similarity=dot(center,owner.profile)/norm;
                System.out.printf("Reference similarity %.3f%n",similarity);
            }
            return;
        }
        File temp=new File(FILE+".tmp");
        try(DataOutputStream out=new DataOutputStream(new FileOutputStream(temp))) {
            for(float v:center) out.writeFloat(v/norm);
        }
        CallProbe.require(temp.renameTo(FILE),"Cannot install profile");
        System.out.println("Profile ready, segments="+accepted);
    }
    // One background task at most. Never block the audio read on speaker inference.
    private final float[] profile=new float[SIZE];
    private final short[] window=new short[25600];
    private int used;
    private volatile long attenuateUntil;
    private volatile boolean busy;
    private float gain=1;
    Voice() throws IOException {
        try(DataInputStream in=new DataInputStream(new FileInputStream(FILE))) {
            for(int i=0;i<SIZE;i++) profile[i]=in.readFloat();
        }
        CallProbe.require(Math.abs(dot(profile,profile)-1)<.01,"Bad profile");
    }
    void apply(short[] pcm) {
        System.arraycopy(pcm,0,window,used,pcm.length);
        used+=pcm.length;
        if(used==window.length) {
            long power=0;
            for(short v:window) power+=(long)v*v;
            if(!busy && power>window.length*80L*80) {
                short[] input=window.clone();
                busy=true;
                new Thread(()->{
                    try {
                        float score=dot(profile,CallProbe.embedding(input));
                        attenuateUntil=score<.16f?android.os.SystemClock.elapsedRealtime()+950:0;
                    } catch(RuntimeException e) {attenuateUntil=0;}
                    finally {busy=false;}
                },"VoiceMatch").start();
            }
            used=window.length/2;
            System.arraycopy(window,used,window,0,used);
        }
        float target=android.os.SystemClock.elapsedRealtime()<attenuateUntil?.32f:1f;
        float step=(target-gain)/pcm.length;
        for(int i=0;i<pcm.length;i++) pcm[i]=(short)(pcm[i]*(gain+=step));
        gain=target;
    }
}
