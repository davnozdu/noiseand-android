// Capture routes the cellular bridge may replace. Types are AudioDeviceInfo constants.
public class RouteTest {
    public static void main(String[] args) {
        int mic=15, wired=3, usb=22, sco=7, ble=26, earpiece=1, speaker=2;
        assert CallProbe.allowed(mic,earpiece,false,true);
        assert !CallProbe.allowed(mic,earpiece,false,false) : "built-in mic without echo cancellation";
        assert !CallProbe.allowed(mic,speaker,true,true);
        assert !CallProbe.allowed(mic,speaker,false,true) : "speaker route before the speakerphone flag";
        assert CallProbe.allowed(wired,wired,false,false);
        assert CallProbe.allowed(usb,usb,false,false);
        assert CallProbe.allowed(sco,sco,false,false);
        assert CallProbe.allowed(ble,ble,false,false);
        assert !CallProbe.allowed(mic,sco,false,true);
    }
}
