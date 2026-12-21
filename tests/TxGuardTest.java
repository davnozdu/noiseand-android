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
        // Reconstruct the two loss windows from the 10:44 call.
        TxGuard replay=new TxGuard();
        for(int i=0;i<=1159;i++) {
            boolean speech=(i>=34 && i<104) || (i>=446 && i<1048) || i==1159;
            int action=replay.observe(i,speech?1000:0,speech?500:0,640*i);
            int expected=(i==34 || i==446 || i==1159)?1:(i==128 || i==1072)?-1:0;
            assert action==expected : i;
        }
        // Faults must back off without permanently disabling speech.
        TxGuard repeated=new TxGuard();
        int block=24;
        for(int cycle=0;cycle<20;cycle++) {
            int waiting=0;
            while(repeated.observe(block++,1200,800,block*640)==0) {
                waiting++;
                assert waiting<=160;
            }
            assert waiting==(cycle==0?0:10<<Math.min(cycle-1,4));
            for(int n=1;n<=25;n++) {
                int action=repeated.observe(block++,0,0,block*640);
                assert action==(n==25?-1:0);
            }
        }
        TxGuard stalled=new TxGuard();
        assert stalled.observe(25,500,500,640)==1;
        try {
            for(int i=26;i<36;i++) stalled.observe(i,500,500,640);
            throw new AssertionError("stalled playback");
        } catch(IllegalStateException expected) { assert expected.getMessage().contains("stalled"); }
    }
}
