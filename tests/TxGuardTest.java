public class TxGuardTest {
    public static void main(String[] args) {
        TxGuard g=new TxGuard();
        assert g.observe(24,1000,500,640)==1;
        for(int i=25;i<100;i++) assert g.observe(i,8,0,i*640)==0 && g.active;
        for(int i=100;i<124;i++) assert g.observe(i,0,0,i*640)==0;
        assert g.observe(124,0,0,124*640)==-1 && !g.active;
        for(int i=125;i<135;i++) assert g.observe(i,1200,800,i*640)==0;
        assert g.observe(135,1200,800,135*640)==1;
        for(int i=136;i<160;i++) assert g.observe(i,3000,0,i*640)==0;
        assert g.observe(160,3000,0,160*640)==-2;
        TxGuard stalled=new TxGuard();
        assert stalled.observe(25,500,500,640)==1;
        try {
            for(int i=26;i<36;i++) stalled.observe(i,500,500,640);
            throw new AssertionError("stalled playback");
        } catch(IllegalStateException expected) { assert expected.getMessage().contains("stalled"); }
    }
}
