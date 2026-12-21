// 40 ms frames. A denoised pause is normal even when the output is digital zero.
final class TxGuard {
    private int empty, suppressed, stalled, lastHead, started, cooldown, rapidLosses;
    boolean active;
    int observe(int block,int raw,int clean,int head) {
        if (!active) {
            if (cooldown>0) { cooldown--; return 0; }
            if (block<24 || raw<=100 || clean<=100 || head==0) return 0;
            started=block;
            lastHead=head;
            active=true;
            empty=suppressed=stalled=0;
            return 1;
        }
        stalled=head==lastHead?stalled+1:0;
        lastHead=head;
        if (stalled>=10) throw new IllegalStateException("TX playback stalled");
        empty=raw==0?empty+1:0;
        suppressed=raw>500 && clean==0?suppressed+1:0;
        if (empty>=25 || suppressed>=25) {
            active=false;
            // Repeated immediate losses can mean the device mutes the capture
            // with TX. Keep the direct path open longer, but never exhaust retries.
            rapidLosses=block-started<75?Math.min(rapidLosses+1,5):0;
            cooldown=10<<Math.max(0,rapidLosses-1);
            return empty>=25?-1:-2;
        }
        return 0;
    }
}
