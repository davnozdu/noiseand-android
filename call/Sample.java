import android.content.Context;
import android.media.*;
import android.util.Base64;
import java.io.*;
import java.nio.*;
import java.nio.charset.StandardCharsets;

final class Sample {
    static final int LENGTH=16*16000;
    static final File DOWNLOAD=new File("/sdcard/Download");
    static final int FLAGS=Base64.NO_WRAP|Base64.URL_SAFE|Base64.NO_PADDING;

    static void list() {
        File[] files=DOWNLOAD.listFiles();
        if(files==null) return;
        for(File f:files) if(f.isFile() && f.getName().matches("(?i).+\\.(wav|m4a|mp3|aac|ogg|opus|flac)"))
            System.out.println("FILE "+Base64.encodeToString(f.getName().getBytes(StandardCharsets.UTF_8),FLAGS));
    }

    static short[] record(Context ctx) {
        AudioRecord r=new AudioRecord.Builder().setContext(ctx).setAudioSource(MediaRecorder.AudioSource.MIC)
            .setAudioFormat(new AudioFormat.Builder().setSampleRate(16000)
            .setChannelMask(AudioFormat.CHANNEL_IN_MONO).setEncoding(AudioFormat.ENCODING_PCM_16BIT).build()).build();
        try {
            short[] pcm=new short[LENGTH];
            r.startRecording();
            CallProbe.require(r.read(pcm,0,LENGTH)==LENGTH,"Recording interrupted");
            return pcm;
        } finally { r.release(); }
    }

    private final short[] out=new short[LENGTH];
    private int pos, phase, samples;
    private double sum;
    private void append(ByteBuffer b,MediaFormat fmt) {
        int rate=fmt.getInteger(MediaFormat.KEY_SAMPLE_RATE);
        int ch=fmt.getInteger(MediaFormat.KEY_CHANNEL_COUNT);
        CallProbe.require(rate>=8000 && rate<=192000 && ch>=1 && ch<=8 &&
            fmt.getInteger(MediaFormat.KEY_PCM_ENCODING,2)==2,"Expected PCM16");
        b.order(ByteOrder.LITTLE_ENDIAN);
        while(b.remaining()>=2*ch && pos<LENGTH) {
            int v=0;
            for(int i=0;i<ch;i++) v+=b.getShort();
            sum+=v/(double)ch;
            samples++;
            phase+=16000;
            if(phase>=rate) {
                short y=(short)(sum/samples);
                while(phase>=rate && pos<LENGTH) {out[pos++]=y;phase-=rate;}
                sum=0;
                samples=0;
            }
        }
    }

    short[] read(String key) throws IOException {
        String name=new String(Base64.decode(key,FLAGS),StandardCharsets.UTF_8);
        File f=new File(DOWNLOAD,name);
        CallProbe.require(f.isFile() && DOWNLOAD.getCanonicalFile().equals(f.getCanonicalFile().getParentFile()),"Invalid file");
        MediaExtractor ex=new MediaExtractor();
        MediaCodec codec=null;
        try(FileInputStream in=new FileInputStream(f)) {
            ex.setDataSource(in.getFD());
            int track=0;
            while(track<ex.getTrackCount() && !ex.getTrackFormat(track).getString(MediaFormat.KEY_MIME).startsWith("audio/")) track++;
            CallProbe.require(track<ex.getTrackCount(),"No audio track");
            ex.selectTrack(track);
            MediaFormat fmt=ex.getTrackFormat(track);
            String mime=fmt.getString(MediaFormat.KEY_MIME);
            if("audio/raw".equals(mime)) {
                ByteBuffer buf=ByteBuffer.allocateDirect(1024*1024);
                while(pos<LENGTH) {
                    buf.clear();
                    int n=ex.readSampleData(buf,0);
                    if(n<0) break;
                    buf.position(0).limit(n);
                    append(buf,fmt);
                    if(!ex.advance()) break;
                }
            } else {
                codec=MediaCodec.createDecoderByType(mime);
                codec.configure(fmt,null,null,0);
                codec.start();
                MediaCodec.BufferInfo info=new MediaCodec.BufferInfo();
                boolean end=false;
                while(pos<LENGTH) {
                    int i=end?-1:codec.dequeueInputBuffer(5000);
                    if(i>=0) {
                        int n=ex.readSampleData(codec.getInputBuffer(i),0);
                        end=n<0;
                        codec.queueInputBuffer(i,0,Math.max(0,n),end?0:ex.getSampleTime(),end?MediaCodec.BUFFER_FLAG_END_OF_STREAM:0);
                        if(!end) ex.advance();
                    }
                    int o=codec.dequeueOutputBuffer(info,5000);
                    if(o>=0) {
                        if(info.size>0) append(codec.getOutputBuffer(o),codec.getOutputFormat(o));
                        codec.releaseOutputBuffer(o,false);
                        if((info.flags&MediaCodec.BUFFER_FLAG_END_OF_STREAM)!=0) break;
                    }
                }
            }
            CallProbe.require(pos>=6*16000,"Need at least six seconds");
            return out;
        } finally {
            if(codec!=null) codec.release();
            ex.release();
        }
    }
}
