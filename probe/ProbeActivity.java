package com.davnozdu.noiseand.probe;

import android.app.Activity;
import android.os.Bundle;
import android.media.*;
import android.content.pm.PackageManager;
import android.util.Log;
import android.widget.*;
import java.nio.*;

/** Local capture smoke test. Never saves or transmits microphone audio. */
public final class ProbeActivity extends Activity {
    private TextView status;
    private volatile boolean busy;
    private volatile boolean cancelled;
    private void report(String text) {
        Log.i("NoiseAndProbe", text);
        runOnUiThread(() -> status.append(text+"\n"));
    }
    @Override public void onCreate(Bundle b) {
        super.onCreate(b);
        LinearLayout layout=new LinearLayout(this);layout.setOrientation(1);layout.setPadding(32,48,32,24);
        TextView title=new TextView(this);title.setText("NoiseAnd\nПроверка микрофона");title.setTextSize(26);layout.addView(title);
        status=new TextView(this);status.setText("Тест занимает около 12 секунд. Аудио не сохраняется и не отправляется.\n");
        Button phone=new Button(this);phone.setText("Проверить микрофон телефона");layout.addView(phone);
        Button headset=new Button(this);headset.setText("Проверить микрофон гарнитуры");layout.addView(headset);
        ScrollView scroll=new ScrollView(this);scroll.addView(status);layout.addView(scroll);
        setContentView(layout);
        phone.setOnClickListener(v -> begin(false));headset.setOnClickListener(v -> begin(true));
        if(checkSelfPermission("android.permission.RECORD_AUDIO")!=PackageManager.PERMISSION_GRANTED)
            requestPermissions(new String[]{"android.permission.RECORD_AUDIO","android.permission.BLUETOOTH_CONNECT"},1);
        if(getIntent().getBooleanExtra("autotest",false)) begin(getIntent().getBooleanExtra("headset",false));
    }
    @Override public void onDestroy(){cancelled=true;super.onDestroy();}
    private void begin(boolean headset) {
        if(busy)return;
        if(checkSelfPermission("android.permission.RECORD_AUDIO")!=PackageManager.PERMISSION_GRANTED){report("Разрешите доступ к микрофону.");return;}
        busy=true;cancelled=false;
        new Thread(() -> {
            AudioManager manager=(AudioManager)getSystemService(AUDIO_SERVICE);
            int oldMode=manager.getMode();AudioDeviceInfo oldComm=manager.getCommunicationDevice();
            try {
                AudioDeviceInfo preferred=null;
                for(AudioDeviceInfo d:manager.getDevices(AudioManager.GET_DEVICES_INPUTS)) {
                    int t=d.getType();report("Вход id="+d.getId()+" type="+t);
                    boolean external=t==AudioDeviceInfo.TYPE_WIRED_HEADSET||t==AudioDeviceInfo.TYPE_USB_HEADSET||t==AudioDeviceInfo.TYPE_USB_DEVICE||t==AudioDeviceInfo.TYPE_BLUETOOTH_SCO||t==AudioDeviceInfo.TYPE_BLE_HEADSET;
                    if(headset?external:t==AudioDeviceInfo.TYPE_BUILTIN_MIC)preferred=d;
                }
                if(preferred==null){report(headset?"Микрофон гарнитуры не обнаружен.":"Микрофон телефона не обнаружен.");return;}
                if(headset&&(preferred.getType()==AudioDeviceInfo.TYPE_BLUETOOTH_SCO||preferred.getType()==AudioDeviceInfo.TYPE_BLE_HEADSET)) {
                    manager.setMode(AudioManager.MODE_IN_COMMUNICATION);
                    boolean routed=false;
                    for(AudioDeviceInfo d:manager.getAvailableCommunicationDevices()) {
                        if(d.getType()==preferred.getType()) {routed=manager.setCommunicationDevice(d);break;}
                    }
                    if(!routed){report("Android не разрешил маршрут Bluetooth-микрофона.");return;}
                }
                for(int mode=0;mode<4&&!cancelled;mode++)test(preferred,mode);
                report("Готово. Проверка загрузки модели: adb logcat -s NoiseAnd:I NoiseAndProbe:I");
            } catch(Exception e){report("Ошибка: "+e);}
            finally {
                if(headset) {if(oldComm!=null)manager.setCommunicationDevice(oldComm);else manager.clearCommunicationDevice();manager.setMode(oldMode);}
                busy=false;
            }
        },"NoiseAndProbe").start();
    }
    private void test(AudioDeviceInfo preferred,int mode) {
        int rate=mode==0?16000:mode==1?48000:mode==2?44100:16000;
        int encoding=mode==2?AudioFormat.ENCODING_PCM_FLOAT:AudioFormat.ENCODING_PCM_16BIT;
        int bytesPerSample=encoding==AudioFormat.ENCODING_PCM_FLOAT?4:2;
        int size=Math.max(rate*bytesPerSample/5,AudioRecord.getMinBufferSize(rate,AudioFormat.CHANNEL_IN_MONO,encoding));
        AudioRecord record=new AudioRecord.Builder().setAudioSource(mode==3?MediaRecorder.AudioSource.VOICE_COMMUNICATION:MediaRecorder.AudioSource.MIC)
            .setAudioFormat(new AudioFormat.Builder().setSampleRate(rate).setChannelMask(AudioFormat.CHANNEL_IN_MONO).setEncoding(encoding).build()).setBufferSizeInBytes(size).build();
        try {
            record.setPreferredDevice(preferred);
            short[] shorts=new short[rate/25];float[] floats=new float[rate/25];byte[] bytes=new byte[rate/25*2];ByteBuffer direct=ByteBuffer.allocateDirect(rate/25*2).order(ByteOrder.nativeOrder());
            record.startRecording();
            AudioDeviceInfo routed=record.getRoutedDevice();
            report("START mode="+mode+" rate="+record.getSampleRate()+" requested="+preferred.getType()+" routed="+(routed==null?"pending":routed.getType()));
            long total=0;double energy=0;int zeros=0;
            while(total<rate*3&&!cancelled) {
                int n;
                if(mode==0) {
                    n=record.read(shorts,0,shorts.length);if(n>0)for(int i=0;i<n;i++){energy+=(double)shorts[i]*shorts[i]/1073741824.0;if(shorts[i]==0)zeros++;}
                }else if(mode==1){n=record.read(bytes,0,bytes.length);n=n>0?n/2:n;}
                else if(mode==2){n=record.read(floats,0,floats.length,AudioRecord.READ_BLOCKING);}
                else{n=record.read(direct,direct.capacity());n=n>0?n/2:n;}
                if(n<=0)throw new IllegalStateException("read="+n);
                total+=n;
            }
            routed=record.getRoutedDevice();
            report("PASS mode="+mode+" samples="+total+" routed="+(routed==null?-1:routed.getType())+(mode==0?" rms="+Math.sqrt(energy/Math.max(1,total))+" zeros="+zeros:""));
        } finally {record.stop();record.release();}
    }
}
