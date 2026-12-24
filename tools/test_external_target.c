#include "../runtime/nvn/vulkan/target_mailbox.h"
#include <assert.h>
#include <stdio.h>
static unsigned refs;
static void retain(void *p) { assert(p); ++refs; }
static void release(void *p) { assert(p && refs); --refs; }
static ARTarget target(unsigned gen) {
    retain((void *)1);
    return (ARTarget){.generation=gen,.window=(void *)1,.width=1920,.height=1080,.refresh_hz=60};
}
int main(void) {
    ARTargetMailbox m;
    assert(ar_target_init(&m,retain,release)==0);
    assert(ar_target_publish(&m,target(1)));
    ARTarget a=ar_target_snapshot(&m);
    assert(a.generation==1 && refs==2);
    // Revocation releases the publisher's ref, not the render owner's.
    assert(ar_target_revoke(&m,1) && refs==1 && !ar_target_current(&m,1));
    assert(!ar_target_publish(&m,target(1)) && refs==1);
    assert(ar_target_publish(&m,target(2)) && refs==2);
    assert(!ar_target_revoke(&m,1) && ar_target_current(&m,2));
    ar_target_release(&m,&a);
    assert(refs==1);
    // Revocation can arrive before a surface callback.
    assert(ar_target_revoke(&m,3) && refs==0);
    assert(!ar_target_publish(&m,target(3)) && refs==0);
    assert(ar_target_publish(&m,target(4)) && refs==1);
    ar_target_destroy(&m);
    assert(refs==0);
    puts("external target generations OK");
    return 0;
}
