/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "fte3600_device_session.h"
#include "fte3600_legacy.h"
#include "fte3600_fw9369_grayscale.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static const char *test_name;
#define CHECK(x) do { if (!(x)) {fprintf(stderr,"%s:%d %s: %s\n",__FILE__,__LINE__,test_name,#x);abort();} } while(0)
struct event { int kind;uint32_t status,value;size_t length;const uint8_t *tx,*response;size_t size,offset; };
struct fixture { const char *name;const struct event *events;size_t count;enum fte3600_factory_model model;uint16_t chip,raw,width,height,extra;
    const uint8_t *pram;size_t pram_length;const uint8_t *app;size_t app_length;const uint8_t *firmware;size_t firmware_length;const struct event *negative;size_t negative_count,unconfirmed_stop; };
#include "device_session_fixtures.h"
/* FT9769 raw-array flow: every arm resets the part and captures a DAC-centering
 * frame plus a no-finger reference frame; the finger frame follows on IRQ. */
static int raw_array(const struct fixture *f) { return f->model==FTE3600_MODEL_FT9769; }
static inline unsigned per_request(const struct fixture *f) { return raw_array(f)?3:1; }
struct bus {
    const struct fixture *fixture;size_t next;
    uint16_t words[32768];uint8_t bytes[256],mode;
    uint64_t clock,calls;unsigned frames,measurements,version_reads,uploads;
    size_t frame_position;unsigned pattern;
    int fail_fifo,wait_failure,latched,frame_absent,unhealthy,finger,irq_finger,hold_finger;
    unsigned contact_percent;
    int contaminate_reference;
    uint32_t recovery_failure;
    unsigned recovery_gpio_calls,recovery_sync_calls;
    int fail_recovery_gpio;
    unsigned linux_policy_reads,linux_policy_writes;
    unsigned application_probe,application_reads,application_wakes;
    int application_reject,application_io_error;
    int low10_calibration_fifo;
};
static const struct event *event(struct bus *b,int kind)
{
    if (b->next>=b->fixture->count) return NULL;
    const struct event *e=&b->fixture->events[b->next++];CHECK(e->kind==kind);return e;
}
static int is_legacy(const struct fixture *f) { return f->model==1 || f->model==2 || f->model==3 || f->model==5; }
static void record_write(struct bus *b,const uint8_t *tx,size_t n)
{
    if (n>=8 && tx[0]==5 && tx[1]==0xfa) {
        size_t at=((size_t)(tx[2]&127)<<8)|tx[3];
        for (size_t i=6;i+1<n && at<32768;i+=2,++at) b->words[at]=(uint16_t)((tx[i]<<8)|tx[i+1]);
    }
    if (n==5 && tx[0]==0x11 && tx[1]==0xee) b->bytes[tx[2]]=tx[3];
    if (n==3) {
        if (tx[0]==0x5a || tx[0]==0xc0) b->mode=0x50;
        if (tx[0]==0xc4 || tx[0]==0xc8) { b->mode=0x54;b->frame_position=0; }
        /* Finger-detect armed: a finger lands at once, unless the runtime test
         * delivers it with its fake interrupt instead (irq_finger). */
        if (tx[0]==0xc2 && !b->irq_finger) b->finger=1;
    }
}
static uint16_t sample(struct bus *b,size_t i)
{
    if (b->fixture->model==6) return (uint16_t)(1850+(i*17+b->pattern*41)%170);
    return (uint16_t)(1200+(i*53+b->pattern*89)%2400);
}
static uint32_t spi(void *context,uint8_t *tx,size_t n)
{
    struct bus *b=context;++b->calls;
    if (b->application_probe) {
        if(n==1&&tx[0]==0x70) {CHECK(b->application_wakes<2);++b->application_wakes;return 0;}
        CHECK(b->application_wakes==2);
        static const uint8_t registers[]={0x20,0x14,0x15,0x1a,0x3c};
        /* Independent signatures from the frozen profile fixtures. */
        static const uint8_t firmware[]={0,0x40,0x30,0x30,0,0x23};
        static const uint8_t agc[]={0,0x10,0x31,0x31,0,0x13};
        unsigned model=b->fixture->model;
        const uint8_t values[]={0xa5,(uint8_t)b->fixture->width,(uint8_t)b->fixture->height,
            is_legacy(b->fixture)?firmware[model]:0,is_legacy(b->fixture)?agc[model]:0};
        unsigned at=b->application_reads++;
        CHECK(at<5&&n==(at?5:6)&&tx[0]==0x10&&tx[1]==0xef&&tx[2]==registers[at]);
        if (b->application_io_error) {
            b->application_probe=0;b->latched=5;return UINT32_C(0xc0000185);
        }
        tx[4]=values[at];if(!at)tx[5]=0x5a;
        if (b->application_reject==(int)at+1) {
            tx[4]^=1;
        }
        if (!at&&b->application_reject==6)tx[5]^=1;
        if ((!at&&(b->application_reject==1||b->application_reject==6))||at==4) {
            b->application_probe=0;
            if(!b->application_reject&&is_legacy(b->fixture))b->next=b->fixture->count;
        }
        return 0;
    }
    /* Keep the original component transcript immutable. Hardware startup adds
     * a separately specified Linux policy between direction and final ACK. */
    if (b->fixture->model==FTE3600_MODEL_FW9369 && b->next<b->fixture->count) {
        const struct event *next=&b->fixture->events[b->next];
        if (next->kind==0 && next->length==8 && next->tx[0]==5 &&
            next->tx[2]==0x9a && next->tx[3]==0x84 && next->tx[7]==0x2f &&
            n>=8 && tx[2]==0x9a && tx[3]==0x83) {
            if (n==12 && tx[0]==4) {
                CHECK(b->linux_policy_reads==b->linux_policy_writes);
                ++b->linux_policy_reads;
                tx[6]=(uint8_t)(b->words[0x1a83]>>8);tx[7]=(uint8_t)b->words[0x1a83];
            } else {
                CHECK(n==8 && tx[0]==5 && b->linux_policy_reads==b->linux_policy_writes+1);
                uint16_t expected=(uint16_t)((b->words[0x1a83]&0xff80)|0x16);
                CHECK(tx[6]==(uint8_t)(expected>>8) && tx[7]==(uint8_t)expected);
                ++b->linux_policy_writes;record_write(b,tx,n);
            }
            return 0;
        }
    }
    const struct event *e=event(b,0);
    if (e) {
        if (n!=e->length || memcmp(tx,e->tx,n)) {
            fprintf(stderr,"%s event %zu n=%zu expected=%zu first=%02x/%02x\n",test_name,b->next-1,n,e->length,tx[0],e->tx[0]);
            for(size_t j=0;j<n && j<16;++j) {fprintf(stderr,"%02x/%02x ",tx[j],j<e->length?e->tx[j]:0);}
            fputc(10,stderr);abort();
        }
        record_write(b,tx,n);
        if (e->size) memcpy(tx+e->offset,e->response,e->size);
        if (b->low10_calibration_fifo && n >= 8 && e->tx[0] == 6 && e->tx[1] == 0xf9) {
            for (size_t i = 6; i + 1 < n - 2; i += 2) {
                unsigned pixel = ((unsigned) tx[i] << 8 | tx[i + 1]) & 0x0ffc;
                tx[i] = (uint8_t) (pixel >> 10);
                tx[i + 1] = (uint8_t) (pixel >> 2);
            }
        }
        return e->status;
    }
    if ((n>1000 && (tx[0]==6 || tx[0]==0x90 || (tx[0]==4 && tx[2]==0x34))) && b->fail_fifo) {
        b->latched=5;return UINT32_C(0xc0000185);
    }
    if (b->recovery_failure && n==2 && tx[0]==0x55 && tx[1]==0xaa) {
        ++b->recovery_sync_calls;return b->recovery_failure;
    }
    if (n==10246 && tx[0]==6) {
        for (size_t i=0;i<5120;++i) {uint16_t v=sample(b,i);tx[6+2*i]=(uint8_t)(v>>8);tx[7+2*i]=(uint8_t)v;}
        ++b->frames;return 0;
    }
    if (tx[0]==6 && n>=8 && tx[1]==0xf9) {
        if(b->contaminate_reference)b->finger=b->frames%2;
        size_t count=(n-8)/2;
        for (size_t i=0;i<count;++i) {size_t at=b->frame_position+i;uint16_t v=sample(b,at);if (b->finger && (!b->contact_percent || at/b->fixture->width < (size_t)b->fixture->height*b->contact_percent/100)) v-=(uint16_t)(300+at*7%60+b->pattern*20);tx[6+2*i]=(uint8_t)(v>>8);tx[7+2*i]=(uint8_t)v;}
        tx[n-2]=tx[n-1]=0;b->frame_position+=count;
        size_t samples=(size_t)b->fixture->width*(b->fixture->height+b->fixture->extra);
        if (b->frame_position==samples) {++b->frames;if(!b->hold_finger)b->finger=0;}
        return 0;
    }
    if (n>=4 && (tx[0]==0xff || tx[0]==0x91 || tx[0]==0x90)) {
        if (tx[0]==0xff && n>=9) {tx[7]=0x55;tx[8]=0xaa;}
        else if (tx[0]==0x91 && n==39) {memset(tx+7,0,32);tx[26]=0x93;tx[27]=0x68;tx[28]=0x13;}
        else if (tx[0]==0x90 && n==5127) {for (size_t i=0;i<5120;++i) tx[7+i]=(uint8_t)(i+b->pattern);++b->frames;}
        return 0;
    }
    if (n>1000 && tx[0]==4 && tx[2]==0x34) {
        for (size_t i=8;i<n;++i) tx[i]=(uint8_t)(i-8+b->pattern);
        ++b->frames;return 0;
    }
    if (n>=5 && tx[0]==0x10 && tx[1]==0xef) {
        uint8_t reg=tx[2];
        if (reg==0x20 && n==6) {tx[4]=b->unhealthy?0:0xa5;tx[5]=b->unhealthy?0:0x5a;}
        else if (reg==0x1d) tx[4]=b->frame_absent?0:1;
        else if (reg==0x1a || reg==0x3c) {
            static const uint8_t firmware[]={0,0x40,0x30,0x30,0,0x23};
            static const uint8_t agc[]={0,0x10,0x31,0x31,0,0x13};
            tx[4]=reg==0x1a?firmware[b->fixture->model]:agc[b->fixture->model];++b->version_reads;
            if (b->recovery_failure) tx[4]^=1; /* Force the reviewed LOAD path. */
            b->unhealthy=0;
        } else tx[4]=b->bytes[reg];
        return 0;
    }
    if (n==5 && tx[0]==8 && tx[1]==0xf7) {tx[4]=tx[2]==0x80?b->mode:b->bytes[tx[2]];return 0;}
    if (n>=10 && tx[0]==4 && tx[1]==0xfb) {
        size_t at=((size_t)(tx[2]&127)<<8)|tx[3];
        /* Identification after the transcript: silicon id, and the 0x1816 window
         * marker that remaps 0x9391 to 0x9395 for the remap fixture. */
        /* 0x1a82 bit 3 is the latched finger-detect event: raw-array fixtures
         * only report it while the synthetic finger is present. */
        uint16_t v=at==0x1a82?((b->finger||!raw_array(b->fixture))?0x28:0x20):at==0x1a8b?b->fixture->raw:
                   (at==0x1816 && b->fixture->chip==0x9395 && b->fixture->raw==0x9391)?0x0fff:b->words[at];
        memset(tx+6,0,n-6);tx[6]=(uint8_t)(v>>8);tx[7]=(uint8_t)v;
        if (n==14 || n==16) ++b->measurements;
        return 0;
    }
    if (n>22 && tx[0]==5) ++b->uploads;
    record_write(b,tx,n);return 0;
}
static void ms(void *context,uint32_t n)
{struct bus *b=context;if(b->application_probe){CHECK(n==5&&b->application_wakes==1);b->clock+=(uint64_t)n*1000;return;}const struct event *e=event(b,2);if(e) CHECK(e->value==n);b->clock+=(uint64_t)n*1000;if(b->wait_failure)b->latched=4;}
static void us(void *context,uint32_t n)
{struct bus *b=context;const struct event *e=event(b,3);if(e) CHECK(e->value==n);b->clock+=n;}
static uint32_t gpio(void *context,int level)
{
    struct bus *b=context;const struct event *e=event(b,1);
    if(e){CHECK((int)e->value==level);return e->status;}
    if(b->recovery_failure) {
        ++b->recovery_gpio_calls;
        if(b->fail_recovery_gpio) return b->recovery_failure;
    }
    return 0;
}
static uint32_t boundary(void *context,enum fte3600_factory_boundary value)
{(void)context;CHECK(value>=0 && value<=FTE3600_BOUNDARY_FRAMEWORK_FINISH);return 0;}
static uint32_t now(void *context) {return (uint32_t)(((struct bus *)context)->clock/1000);}
static int error(void *context) {return ((struct bus *)context)->latched;}
static void clear(void *context) {((struct bus *)context)->latched=0;}
static struct fte3600_device_config config(struct bus *b,int firmware)
{
    struct fte3600_device_config c={.io={b,spi,ms,us,gpio,boundary,now,error,clear,NULL}};
    if (firmware && b->fixture->model==4) {
        c.startup.pram=(struct fte3600_ft9368_boot_image){b->fixture->pram,b->fixture->pram_length,(b->fixture->pram_length+127)/128*128};
        c.startup.application=(struct fte3600_ft9368_boot_image){b->fixture->app,b->fixture->app_length,b->fixture->app_length};
    } else if (firmware && is_legacy(b->fixture)) {
        c.startup.firmware=b->fixture->firmware;c.startup.firmware_length=b->fixture->firmware_length;
        c.legacy_firmware_model=(enum fte3600_factory_model)b->fixture->model;
    }
    return c;
}
static struct fte3600_device_status status(struct fte3600_device_session *s)
{struct fte3600_device_status r;CHECK(fte3600_device_get_status(s,&r)==0);return r;}
static void success(enum fte3600_device_error e,struct fte3600_device_session *s)
{if(e){struct fte3600_device_status r=status(s);fprintf(stderr,"error %d component %u compat %08x\n",e,r.component_error,r.compatibility_status);}CHECK(e==0);}
static void fw_baseline_expected(struct bus *source,const uint8_t *actual)
{
    /* An independent expected state is initialized from the pinned startup
     * fixture's measured 2052 baseline. No session state is injected/read. */
    struct bus b=*source;b.next=b.fixture->count;b.frames=0;
    struct fte3600_fw9369_startup_state *s=calloc(1,sizeof(*s));CHECK(s);
    *s=(struct fte3600_fw9369_startup_state)FTE3600_FW9369_STARTUP_STATE_INITIALIZER;
    for(size_t i=0;i<5120;++i)s->baseline[i]=2052;
    s->image_dac=55;
    struct fte3600_fw9369_grayscale_workspace *w=calloc(1,sizeof(*w));CHECK(w);
    uint16_t processed[5120];uint8_t expected[5120];
    const struct fte3600_fw9369_grayscale_buffers buffers={NULL,0,processed,5120,expected,5120};
    const struct fte3600_capture_io io={&b,spi,ms};
    CHECK(fte3600_fw9369_grayscale_run(FTE3600_FW9369_GRAYSCALE_CAPTURE,64,80,s,&buffers,w,sizeof(*w),&io,NULL,NULL)==0);
    CHECK(!memcmp(actual,expected,5120));
    memset(s->baseline,0,sizeof(s->baseline));
    CHECK(fte3600_fw9369_grayscale_run(FTE3600_FW9369_GRAYSCALE_CAPTURE,64,80,s,&buffers,w,sizeof(*w),&io,NULL,NULL)==0);
    CHECK(memcmp(actual,expected,5120));free(w);free(s);
}
static void scenario(const struct fixture *f)
{
    test_name=f->name;struct bus *b=calloc(1,sizeof(*b));CHECK(b);b->fixture=f;b->mode=0x50;
    struct fte3600_device_config c=config(b,1);struct fte3600_device_session *s=NULL;
    success(fte3600_device_create(&c,&s),s);CHECK(b->calls==0);
    CHECK(fte3600_device_capture(s)==FTE3600_DEVICE_NOT_READY);
    CHECK(fte3600_device_cancel(s)==0);CHECK(b->calls==0);
    success(fte3600_device_start(s),s);CHECK(b->next==f->count);
    struct fte3600_device_status r=status(s);
    CHECK(r.model==f->model && r.chip_id==f->chip && r.raw_id==f->raw);
    CHECK(r.width==f->width && r.height==f->height && r.extra_rows==f->extra);
    CHECK(r.startup_complete && r.calibration_complete && !r.image_available);
    if (raw_array(f)) {
        const struct fte3600_ft93xx_image_diagnostics *image = &r.modern_startup.image;
        CHECK(r.modern_startup_ran && image->trace_count >= 2);
        const struct fte3600_ft93xx_image_trace_entry *previous = &image->trace[image->trace_count - 2];
        const struct fte3600_ft93xx_image_trace_entry *last = previous + 1;
        CHECK(last->search == previous->search && last->step == previous->step + 1);
        CHECK(abs((int) last->dac - (int) previous->dac) == 1);
        CHECK((last->median_bin > 868) != (previous->median_bin > 868));
        CHECK(last->mode_reply == 0x58 && (last->readiness_reply & 0x20));
        CHECK(last->fifo.words > 0 && last->fifo.minimum <= last->fifo.maximum);
        CHECK(last->fifo.maximum > 0x03ff && (last->fifo.or_mask & 0x0c00));
        CHECK(last->fifo.words_with_bits_10_11 > 0 &&
              last->fifo.words_with_bits_10_11 <= last->fifo.words);
    }
    if(is_legacy(f))CHECK(b->version_reads>=2);
    if(f->model==6)CHECK(r.baseline_crc==3634 && r.calibrated_image_dac==55);
    unsigned measurements=b->measurements;
    uint8_t first[10240],second[10240],untouched[10240];memset(untouched,0xaa,sizeof(untouched));
    success(fte3600_device_arm(s),s);CHECK(fte3600_device_arm(s)==FTE3600_DEVICE_BUSY);
    CHECK(fte3600_device_start(s)==FTE3600_DEVICE_BUSY);
    CHECK(fte3600_device_cancel(s)==FTE3600_DEVICE_CANCELLED);
    uint64_t calls=b->calls;CHECK(fte3600_device_irq(s)==FTE3600_DEVICE_NOT_READY);CHECK(b->calls==calls);
    CHECK(fte3600_device_cancel(s)==0);
    success(fte3600_device_capture(s),s);r=status(s);CHECK(r.image_sequence==1 && r.image_available);
    success(fte3600_device_copy_image(s,1,first,sizeof(first)),s);
    CHECK(fte3600_device_copy_image(s,2,untouched,sizeof(untouched))==FTE3600_DEVICE_NO_FRAME);CHECK(untouched[0]==0xaa);
    if(f->model==6)fw_baseline_expected(b,first);
    b->pattern=1;success(fte3600_device_arm(s),s);success(fte3600_device_irq(s),s);
    /* The cancelled arm and the explicit one take two frames each (DAC centre
     * and reference); capture's own arm finds the finger left by the cancelled
     * arm's detect still on the array, keeps the previous reference after its
     * single centring frame and reports the touch pending; plus two finger frames. */
    unsigned expected_frames=raw_array(f)?2+1+2+2:2;
    r=status(s);if(r.image_sequence!=2 || b->frames!=expected_frames || b->measurements!=measurements)fprintf(stderr,"seq=%llu frames=%u/%u measurements=%u/%u\n",(unsigned long long)r.image_sequence,b->frames,expected_frames,b->measurements,measurements);
    CHECK(r.image_sequence==2 && b->frames==expected_frames && b->measurements==measurements);
    success(fte3600_device_copy_image(s,2,second,sizeof(second)),s);
    CHECK(memcmp(first,second,(size_t)f->width*f->height));
    CHECK(r.width==f->width && r.height==f->height && r.extra_rows==f->extra);
    if(f->model==6) {CHECK(r.baseline_crc==3634);fw_baseline_expected(b,second);}
    if(is_legacy(f)) {
        b->frame_absent=1;CHECK(fte3600_device_capture(s)==FTE3600_DEVICE_NO_FRAME);
        CHECK(status(s).state==FTE3600_DEVICE_ARMED && status(s).image_sequence==2);
        b->frame_absent=0;success(fte3600_device_irq(s),s);CHECK(status(s).image_sequence==3);
        success(fte3600_device_arm(s),s);unsigned versions=b->version_reads;b->unhealthy=1;
        CHECK(fte3600_device_irq(s)==FTE3600_DEVICE_NO_FRAME);
        CHECK(b->version_reads==versions+2 && status(s).image_sequence==3 && status(s).state==FTE3600_DEVICE_ARMED);
        success(fte3600_device_irq(s),s);CHECK(status(s).image_sequence==4);
    }
    r=status(s);uint64_t old=r.image_sequence;
    success(fte3600_device_arm(s),s);b->fail_fifo=1;
    CHECK(fte3600_device_irq(s)==FTE3600_DEVICE_PLATFORM_ERROR);
    CHECK(status(s).image_sequence==old && status(s).state==FTE3600_DEVICE_FAULT);
    success(fte3600_device_copy_image(s,old,untouched,sizeof(untouched)),s);
    CHECK(!memcmp(untouched,second,(size_t)f->width*f->height));
    calls=b->calls;CHECK(fte3600_device_capture(s)==FTE3600_DEVICE_NOT_READY);CHECK(b->calls==calls);
    /* Recovery reruns the actual frozen startup on this same bus/session. */
    b->fail_fifo=0;b->next=0;b->mode=0x50;b->pattern=2;
    success(fte3600_device_start(s),s);CHECK(!status(s).image_available && status(s).image_sequence==old);
    success(fte3600_device_capture(s),s);CHECK(status(s).image_sequence==old+1);
    b->wait_failure=1;CHECK(fte3600_device_capture(s)==FTE3600_DEVICE_PLATFORM_ERROR);
    CHECK(status(s).image_sequence==old+1);
    fte3600_device_close(s);free(b);printf("PASS %s\n",f->name);
}
static void missing_firmware(void)
{
    test_name="explicit missing and mismatched firmware";
    for(size_t i=0;i<sizeof(fixtures)/sizeof(fixtures[0]);++i) {
        const struct fixture *f=&fixtures[i];if(f->unconfirmed_stop || (!is_legacy(f) && f->model!=4))continue;
        struct bus *b=calloc(1,sizeof(*b));CHECK(b);b->fixture=f;b->mode=0x50;
        struct fte3600_device_config c=config(b,0);struct fte3600_device_session *s=NULL;
        success(fte3600_device_create(&c,&s),s);
        CHECK(fte3600_device_start(s)==FTE3600_DEVICE_MISSING_FIRMWARE);
        CHECK(status(s).model==f->model && !status(s).startup_complete && !status(s).image_available && !b->uploads);
        fte3600_device_close(s);
        if(is_legacy(f)) {
            b->next=0;c=config(b,1);c.legacy_firmware_model=f->model==1?FTE3600_MODEL_FT9348:FTE3600_MODEL_FT9338;
            success(fte3600_device_create(&c,&s),s);CHECK(fte3600_device_start(s)==FTE3600_DEVICE_FIRMWARE_MISMATCH);
            CHECK(!b->version_reads && !b->uploads);fte3600_device_close(s);
        }
        free(b);
    }
}
static void lebook_low10_calibration(void)
{
    test_name = "opt-in FT9769 calibration with right-aligned wire samples";
    for (size_t i = 0; i < sizeof(fixtures) / sizeof(fixtures[0]); ++i) {
        const struct fixture *f = &fixtures[i];
        if (f->chip != 0x9391 || f->raw != 0x9391)
            continue;
        struct bus *b = calloc(1, sizeof(*b));
        CHECK(b);
        b->fixture = f;
        b->mode = 0x50;
        b->low10_calibration_fifo = 1;
        struct fte3600_device_config c = config(b, 0);
        c.startup.probe_ft9769_low10 = 1;
        struct fte3600_device_session *s = NULL;
        success(fte3600_device_create(&c, &s), s);
        success(fte3600_device_start(s), s);
        CHECK(b->next == f->count);
        struct fte3600_device_status r = status(s);
        const struct fte3600_ft93xx_image_diagnostics *image = &r.modern_startup.image;
        CHECK(r.startup_complete && r.calibration_complete && r.modern_startup_ran);
        CHECK(!image->search_failures && !image->low10_format_mismatch && image->trace_count >= 2);
        const struct fte3600_ft93xx_image_trace_entry *last = &image->trace[image->trace_count - 1];
        CHECK(last->fifo.maximum <= 0x03ff && last->median_bin > 255);
        CHECK(last->fifo.words_with_bits_0_1 && !last->fifo.words_with_bits_10_11);
        fte3600_device_close(s);
        memset(b, 0, sizeof(*b));
        b->fixture = f;
        b->mode = 0x50;
        success(fte3600_device_create(&c, &s), s);
        CHECK(fte3600_device_start(s) == FTE3600_DEVICE_STARTUP_ERROR);
        r = status(s);
        CHECK(!r.startup_complete && r.modern_startup_ran && r.modern_startup.image.low10_format_mismatch);
        fte3600_device_close(s);
        free(b);
        puts("PASS opt-in calibration with right-aligned FT9769 samples");
        return;
    }
    CHECK(0);
}

struct lebook_search_bus {
    unsigned dac, captures, initial_timeouts;
    unsigned fdt_commands, fdt_timeouts, fdt_reads, fdt_polls, fdt_ready_after;
    uint8_t mode_reply;
    int oem_fdt;
    size_t image_word, image_words_read;
    uint16_t dac_word, threshold_word, subtraction_word, window_word;
    uint16_t event_mask, latched_events;
};
static uint32_t lebook_search_spi(void *context, uint8_t *buffer, size_t length)
{
    struct lebook_search_bus *bus = context;
    if (length == 3 && (buffer[0] == 0x5a || buffer[0] == 0xc0))
        bus->mode_reply = 0x50;
    if (length == 3 && buffer[0] == 0xc4) {
        bus->captures++;
        bus->image_word = 0;
        bus->mode_reply = 0x54;
    }
    if (length == 3 && buffer[0] == 0xc8) {
        bus->captures++;
        bus->mode_reply = bus->captures > bus->initial_timeouts ? 0x58 : 0;
    }
    if (length == 3 && buffer[0] == 0xc2) {
        bus->fdt_commands++;
        bus->fdt_polls = 0;
    }
    if (length == 5 && buffer[0] == 8 && buffer[1] == 0xf7 && buffer[2] == 0x80)
        buffer[4] = bus->mode_reply;
    if (length >= 8 && buffer[0] == 5 && buffer[2] == 0x98) {
        uint16_t word = (uint16_t) ((uint16_t) buffer[6] << 8 | buffer[7]);
        switch (buffer[3]) {
        case 0x00: bus->window_word = word; break;
        case 0x01: bus->dac_word = word; bus->dac = buffer[7]; break;
        case 0x0c: bus->threshold_word = word; break;
        case 0x12: bus->subtraction_word = word; break;
        }
    }
    if (length >= 8 && buffer[0] == 5 && buffer[2] == 0x9a && buffer[3] == 0x83)
        bus->event_mask = (uint16_t) ((uint16_t) buffer[6] << 8 | buffer[7]);
    if (length >= 10 && buffer[0] == 4 && buffer[1] == 0xfb) {
        int readiness = buffer[2] == 0x9a && buffer[3] == 0x82;
        memset(buffer + 6, 0, length - 6);
        if (readiness && (bus->mode_reply == 0x58 ||
                          (bus->mode_reply == 0x54 && bus->captures > bus->initial_timeouts)))
            buffer[7] = 0x20;
        if (readiness && bus->mode_reply != 0x58 && bus->fdt_commands) {
            bus->fdt_polls++;
            if (bus->fdt_commands > bus->fdt_timeouts && bus->fdt_polls > bus->fdt_ready_after)
                buffer[7] |= 8;
        }
        if (readiness) {
            buffer[6] |= (uint8_t) (bus->latched_events >> 8);
            buffer[7] |= (uint8_t) bus->latched_events;
        }
        if (buffer[2] == 0x9a && buffer[3] == 0x83) {
            buffer[6] = (uint8_t) (bus->event_mask >> 8);
            buffer[7] = (uint8_t) bus->event_mask;
        }
        if (bus->oem_fdt && buffer[2] == 0x98 && buffer[3] == 0x12) {
            buffer[6] = (uint8_t) (bus->subtraction_word >> 8);
            buffer[7] = (uint8_t) bus->subtraction_word;
        }
        if (length == 16 && buffer[2] == 0x80 && buffer[3] == 0xb8) {
            bus->fdt_reads++;
            if (bus->oem_fdt) {
                unsigned reading = bus->threshold_word ? 530 : 200 + 3 * bus->dac;
                for (unsigned channel = 0; channel < 4; ++channel) {
                    unsigned value = reading + channel;
                    buffer[6 + 2 * channel] = (uint8_t) (value >> 8);
                    buffer[7 + 2 * channel] = (uint8_t) value;
                }
            }
        }
    }
    if (length >= 8 && buffer[0] == 6 && buffer[1] == 0xf9 && bus->mode_reply == 0x54) {
        for (size_t i = 6; i + 1 < length - 2; i += 2) {
            size_t row = bus->image_word / 40, column = bus->image_word % 40;
            unsigned value = (row == 0 || row >= 195 || column == 0 || column == 39) ?
                             0xfff : 4 * (200 + 3 * bus->dac) + 3;
            if (value > 0xfff)
                value = 0xfff;
            buffer[i] = (uint8_t) (value >> 8);
            buffer[i + 1] = (uint8_t) value;
            ++bus->image_word;
            ++bus->image_words_read;
        }
    } else if (length >= 8 && buffer[0] == 6 && buffer[1] == 0xf9) {
        /* Approximate the two sides of the measured LeBook crossing.
         * An unacknowledged frame deliberately yields a misleading median. */
        int value = bus->mode_reply == 0x58 ? 844 + 45 * ((int) bus->dac - 189) : 1023;
        unsigned pixel = (unsigned) (value < 0 ? 0 : value > 1023 ? 1023 : value);
        for (size_t i = 6; i + 1 < length - 2; i += 2) {
            buffer[i] = (uint8_t) (pixel >> 8);
            buffer[i + 1] = (uint8_t) pixel;
        }
    }
    return 0;
}
static void lebook_wait_ms(void *context, uint32_t milliseconds)
{
    (void) context;
    (void) milliseconds;
}
static void fte6600_oem_image_calibration(void)
{
    test_name = "FTE6600 full-frame search and readiness gate";
    struct lebook_search_bus bus = {0};
    const struct fte3600_ft93xx_io io = {&bus, lebook_search_spi, lebook_wait_ms};
    struct fte3600_ft93xx_state state = {0};
    struct fte3600_ft93xx_image_controller control;
    struct fte3600_ft93xx_image_result result;
    struct fte3600_ft93xx_image_diagnostics d;
    uint16_t pixels[FTE3600_FT93XX_STARTUP_SAMPLES];
    CHECK(fte3600_ft93xx_configuration(0x9391, 0, &state) == FTE3600_FT93XX_OK);
    CHECK(fte3600_ft93xx_image_controller_defaults(0x9391, 0, &control) == FTE3600_FT93XX_OK);
    state.fte6600_oem_image = 1;
    CHECK(fte3600_ft93xx_image_cal_run(0x9391, 0x9391, &state, &control, FTE3600_FT93XX_IMAGE_BASELINE,
                                      1, pixels, FTE3600_FT93XX_STARTUP_SAMPLES, &result, &io, &d) == FTE3600_FT93XX_OK);
    CHECK(state.dac == 105 && control.statistic == 515);
    CHECK(bus.image_words_read == 8000 * d.captures && d.captures > 1);

    bus = (struct lebook_search_bus) {.initial_timeouts = 1};
    CHECK(fte3600_ft93xx_image_cal_run(0x9391, 0x9391, &state, &control, FTE3600_FT93XX_IMAGE_BASELINE,
                                      1, pixels, FTE3600_FT93XX_STARTUP_SAMPLES, &result, &io, &d) == FTE3600_FT93XX_TRANSPORT_ERROR);
    CHECK(d.readiness_timeouts == 1 && bus.image_words_read == 0);
}

static void fte6600_oem_fdt_calibration(void)
{
    test_name = "OEM FTE6600 FDT baseline and no-ready failure";
    struct lebook_search_bus bus = {.oem_fdt = 1, .subtraction_word = 0x4493};
    const struct fte3600_ft93xx_io io = {&bus, lebook_search_spi, lebook_wait_ms};
    struct fte3600_ft93xx_state state = {0};
    struct fte3600_ft93xx_fdt_controller control;
    struct fte3600_ft93xx_fdt_diagnostics d;
    CHECK(fte3600_ft93xx_configuration(0x9391, 0, &state) == FTE3600_FT93XX_OK);
    state.fte6600_oem_fdt = 1;
    CHECK(fte3600_ft93xx_fdt_controller_defaults(0x9391, 0, 0, &control) == FTE3600_FT93XX_OK);
    CHECK(fte3600_ft93xx_fdt_run(0x9391, 0, 0, &state, &control, FTE3600_FT93XX_FDT_BASELINE,
                                10, NULL, 0, &io, &d) == FTE3600_FT93XX_OK);
    CHECK(d.baseline_valid && d.search_attempts == 1 && control.analog.fdt_dac == 104);
    CHECK(bus.dac_word == 0xc668 && bus.threshold_word == 0x0600 && bus.subtraction_word == 0x0493);
    CHECK(bus.window_word == 2 && bus.fdt_reads == bus.fdt_commands && bus.fdt_reads > 3);
    for (unsigned channel = 0; channel < 4; ++channel)
        CHECK(control.base_down[channel] == 500 + channel && control.base_up[channel] == control.base_down[channel]);

    const unsigned commands = bus.fdt_commands;
    CHECK(fte3600_ft93xx_fdt_run(0x9391, 0, 0, &state, &control, FTE3600_FT93XX_FDT_ARM,
                                1, NULL, 0, &io, &d) == FTE3600_FT93XX_OK);
    CHECK(bus.fdt_commands == commands + 1 && (bus.event_mask & 0x000a) == 0x000a);
    int pending = 0;
    /* The fixture asserts manual-ready for C2. That bit alone must not
     * appear as automatic Down in the OEM arm. */
    CHECK(fte3600_ft93xx_fdt_pending(&io, 1, &pending) == FTE3600_FT93XX_OK && !pending);
    CHECK(fte3600_ft93xx_fdt_pending(&io, 0, &pending) == FTE3600_FT93XX_OK && pending);
    bus.latched_events = 0x0002;
    CHECK(fte3600_ft93xx_fdt_pending(&io, 1, &pending) == FTE3600_FT93XX_OK && pending);

    bus = (struct lebook_search_bus) {.oem_fdt = 1, .fdt_timeouts = 1};
    CHECK(fte3600_ft93xx_fdt_run(0x9391, 0, 0, &state, &control, FTE3600_FT93XX_FDT_BASELINE,
                                10, NULL, 0, &io, &d) == FTE3600_FT93XX_TRANSPORT_ERROR);
    CHECK(d.readiness_timeouts == 1 && bus.fdt_commands == 1 && bus.fdt_polls == 5 && bus.fdt_reads == 0);
}

static void lebook_search_crossing(void)
{
    test_name = "LeBook image search retains bounds across DAC jumps";
    struct lebook_search_bus bus = { .initial_timeouts = 2 };
    const struct fte3600_ft93xx_io io = { &bus, lebook_search_spi, lebook_wait_ms };
    struct fte3600_ft93xx_state state = {0};
    struct fte3600_ft93xx_image_controller controller;
    struct fte3600_ft93xx_image_result result;
    struct fte3600_ft93xx_image_diagnostics d;
    uint16_t pixels[FTE3600_FT93XX_STARTUP_SAMPLES];
    CHECK(fte3600_ft93xx_configuration(0x9391, 0, &state) == FTE3600_FT93XX_OK);
    CHECK(fte3600_ft93xx_image_controller_defaults(0x9391, 0, &controller) == FTE3600_FT93XX_OK);
    controller.probe_ft9769_low10 = 1;
    CHECK(fte3600_ft93xx_image_cal_run(0x9391, 0x9391, &state, &controller,
                                     FTE3600_FT93XX_IMAGE_SEARCH, 1, pixels,
                                     FTE3600_FT93XX_STARTUP_SAMPLES, &result, &io, &d) ==
          FTE3600_FT93XX_OK);
    CHECK(d.search_failures == 0 && d.mode_timeouts == 2 && d.readiness_timeouts == 2);
    CHECK(d.trace_count >= 5 && d.trace_count < 50);
    CHECK(d.trace[0].dac == 124 && d.trace[1].dac == 124 && d.trace[2].dac == 124);
    const struct fte3600_ft93xx_image_trace_entry *first = &d.trace[d.trace_count - 2];
    const struct fte3600_ft93xx_image_trace_entry *second = first + 1;
    CHECK((first->dac == 189 && second->dac == 190) || (first->dac == 190 && second->dac == 189));
    CHECK(first->mode_reply == 0x58 && second->mode_reply == 0x58);
    CHECK((first->readiness_reply & 0x20) && (second->readiness_reply & 0x20));
    CHECK(state.dac == 190);
    puts("PASS LeBook image search confirms both sides of the measured crossing");
}

static void lebook_readiness_recovery(void)
{
    test_name = "LeBook probe retries before reading unacknowledged samples";
    struct lebook_search_bus bus = { .initial_timeouts = 5, .fdt_timeouts = 1, .fdt_ready_after = 8 };
    const struct fte3600_ft93xx_io io = { &bus, lebook_search_spi, lebook_wait_ms };
    struct fte3600_ft93xx_state state = {0};
    struct fte3600_ft93xx_image_controller image;
    struct fte3600_ft93xx_image_result result;
    struct fte3600_ft93xx_image_diagnostics image_d;
    struct fte3600_ft93xx_fdt_controller fdt;
    struct fte3600_ft93xx_fdt_diagnostics fdt_d;
    uint16_t pixels[FTE3600_FT93XX_STARTUP_SAMPLES], values[4];
    CHECK(fte3600_ft93xx_configuration(0x9391, 0, &state) == FTE3600_FT93XX_OK);
    state.probe_wait_ready = 1;
    CHECK(fte3600_ft93xx_fdt_controller_defaults(0x9391, 0, 0, &fdt) == FTE3600_FT93XX_OK);
    CHECK(fte3600_ft93xx_fdt_run(0x9391, 0, 0, &state, &fdt, FTE3600_FT93XX_FDT_SAMPLE,
                                0, values, 4, &io, &fdt_d) == FTE3600_FT93XX_OK);
    CHECK(bus.fdt_commands == 2 && bus.fdt_reads == 1);
    CHECK(fdt_d.extra_readiness_polls > 0 && !fdt_d.readiness_timeouts);
    CHECK(!fdt_d.transport.ready_unacknowledged);

    CHECK(fte3600_ft93xx_image_controller_defaults(0x9391, 0, &image) == FTE3600_FT93XX_OK);
    image.probe_ft9769_low10 = 1;
    CHECK(fte3600_ft93xx_image_cal_run(0x9391, 0x9391, &state, &image, FTE3600_FT93XX_IMAGE_SEARCH,
                                     1, pixels, FTE3600_FT93XX_STARTUP_SAMPLES, &result, &io,
                                     &image_d) == FTE3600_FT93XX_OK);
    CHECK(image_d.capture_retries == 5 && !image_d.mode_timeouts && !image_d.readiness_timeouts);
    CHECK(image_d.trace[0].mode_reply == 0x58 && (image_d.trace[0].readiness_reply & 0x20));
    CHECK(state.dac == 190);

    bus.fdt_commands = 0;
    bus.fdt_timeouts = 100;
    state.subtract_baseline = 1;
    CHECK(fte3600_ft93xx_fdt_run(0x9391, 0, 0, &state, &fdt, FTE3600_FT93XX_FDT_SAMPLE,
                                0, values, 4, &io, &fdt_d) == FTE3600_FT93XX_TRANSPORT_ERROR);
    CHECK(bus.fdt_commands == 3 && bus.fdt_reads == 1 && fdt_d.readiness_timeouts == 1);
    CHECK(fdt_d.timeout_subtract_baseline == 1 && fdt_d.timeout_status_or == 0);
    CHECK(fdt_d.transport.ready_unacknowledged);
    puts("PASS LeBook readiness retries require a fresh acknowledgment before each read");
}
static void incomplete_calibration(void)
{
    test_name="compatibility success is not acknowledged calibration";
    for(size_t i=0;i<sizeof(fixtures)/sizeof(fixtures[0]);++i) {
        if(!fixtures[i].negative)continue;
        struct fixture f=fixtures[i];f.events=f.negative;f.count=f.negative_count;
        struct bus *b=calloc(1,sizeof(*b));CHECK(b);b->fixture=&f;b->mode=0x50;
        struct fte3600_device_config c=config(b,0);struct fte3600_device_session *s=NULL;
        success(fte3600_device_create(&c,&s),s);
        CHECK(fte3600_device_start(s)==FTE3600_DEVICE_CALIBRATION_ERROR);
        struct fte3600_device_status r=status(s);
        CHECK(!r.compatibility_status && !r.startup_complete && !r.image_available);
        CHECK(r.chip_id==f.chip && r.raw_id==f.raw && r.width==f.width && r.height==f.height);
        uint64_t calls=b->calls;CHECK(fte3600_device_capture(s)==FTE3600_DEVICE_NOT_READY);CHECK(b->calls==calls);
        fte3600_device_close(s);free(b);
    }
}
static void refuse_guessed_firmware(void)
{
    test_name="no forced firmware into unidentified device";
    for(size_t i=0;i<sizeof(fixtures)/sizeof(fixtures[0]);++i) {
        const struct fixture *f=&fixtures[i];if(!f->unconfirmed_stop)continue;
        for(int supplied=0;supplied<=1;++supplied) {
            struct bus *b=calloc(1,sizeof(*b));CHECK(b);b->fixture=f;b->mode=0x50;
            struct fte3600_device_config c=config(b,supplied);struct fte3600_device_session *s=NULL;
            success(fte3600_device_create(&c,&s),s);
            CHECK(fte3600_device_start(s)==FTE3600_DEVICE_UNSUPPORTED);
            struct fte3600_device_status r=status(s);
            CHECK(r.component_error==FTE3600_FACTORY_INTEGRATION_UNCONFIRMED_IDENTITY);
            CHECK(r.model==FTE3600_MODEL_UNKNOWN && !r.startup_complete && !r.image_available);
            CHECK(b->next==f->unconfirmed_stop && !b->uploads);
            fte3600_device_close(s);free(b);
        }
    }
}
static uint32_t simulated_release_and_sync(void *context,uint32_t *gpio_status)
{
    uint8_t sync[2]={0x55,0xaa};
    *gpio_status=gpio(context,1);
    return *gpio_status?*gpio_status:spi(context,sync,sizeof(sync));
}
static void legacy_terminal_recovery_errors(void)
{
    test_name="legacy recovery preserves terminal absence";
    for(size_t i=0;i<sizeof(fixtures)/sizeof(fixtures[0]);++i) {
        const struct fixture *f=&fixtures[i];if(f->unconfirmed_stop || !is_legacy(f))continue;
        for(int compound=0;compound<=1;++compound)
        for(int absent=0;absent<=1;++absent) for(int gpio_error=0;gpio_error<=1;++gpio_error) {
            struct bus *b=calloc(1,sizeof(*b));CHECK(b);b->fixture=f;b->mode=0x50;
            struct fte3600_device_config c=config(b,1);struct fte3600_device_session *s=NULL;
            c.io.release_and_sync=compound?simulated_release_and_sync:NULL;
            success(fte3600_device_create(&c,&s),s);success(fte3600_device_start(s),s);
            success(fte3600_device_arm(s),s);
            b->unhealthy=1;b->recovery_failure=absent?UINT32_C(0xc000000e):UINT32_C(0xc0000185);
            b->fail_recovery_gpio=gpio_error;
            CHECK(fte3600_device_irq(s)==FTE3600_DEVICE_PLATFORM_ERROR);
            struct fte3600_device_status r=status(s);unsigned attempts=absent?1:5;
            CHECK(r.component_error==(unsigned)(absent?FTE3600_LEGACY_BOOT_DEVICE_ABSENT:FTE3600_LEGACY_BOOT_IO_ERROR));
            CHECK(b->recovery_gpio_calls==attempts*(gpio_error?1:3));
            CHECK(b->recovery_sync_calls==(gpio_error?0:attempts));
            CHECK((gpio_error?r.last_gpio_status:r.last_spi_status)==b->recovery_failure);
            CHECK(r.state==FTE3600_DEVICE_FAULT && !r.image_available && !r.image_sequence && !b->frames);
            uint64_t calls=b->calls;CHECK(fte3600_device_capture(s)==FTE3600_DEVICE_NOT_READY);CHECK(b->calls==calls);
            fte3600_device_close(s);free(b);
        }
    }
    puts("PASS terminal legacy SPI/GPIO absence stops recovery; ordinary errors retain five attempts");
}
static void fte6600_image_layout(void)
{
    test_name = "FTE6600 OEM full-frame sample layout";
    const struct fixture *f = NULL;
    for (size_t i = 0; i < sizeof(fixtures) / sizeof(fixtures[0]); ++i) {
        if (fixtures[i].chip == 0x9391 && fixtures[i].raw == 0x9391) {
            f = &fixtures[i];
            break;
        }
    }
    CHECK(f);
    struct bus *b = calloc(1, sizeof(*b));
    CHECK(b);
    b->fixture = f;
    struct fte3600_ft93xx_io io = {b, spi, ms};
    struct fte3600_ft93xx_geometry geometry = {f->width, f->height, f->extra};
    struct fte3600_ft93xx_state state;
    size_t size;
    CHECK(fte3600_ft93xx_payload_size(&geometry, 1, &size) == FTE3600_FT93XX_OK);
    uint8_t *pixels = malloc(size);
    CHECK(pixels);
    /* Exercise the existing capture transport after the startup fixture. */
    b->next = f->count;
    b->mode = 0x50;
    CHECK(fte3600_ft93xx_raw_image_state(f->raw, &state) == FTE3600_FT93XX_OK);
    struct fte3600_ft93xx_diagnostics d;
    CHECK(fte3600_ft93xx_capture_retained(f->chip, f->raw, &geometry, &state, 1, pixels, size, &io, &d) == FTE3600_FT93XX_OK);
    uint16_t legacy_pixel;
    memcpy(&legacy_pixel, pixels + 2, sizeof(legacy_pixel));
    CHECK(fte3600_ft93xx_raw_image_state(f->raw, &state) == FTE3600_FT93XX_OK);
    CHECK(fte3600_ft93xx_capture_fte6600(&geometry, &state, pixels, size, &io, &d) == FTE3600_FT93XX_OK);
    uint16_t oem_pixel;
    memcpy(&oem_pixel, pixels + 2, sizeof(oem_pixel));
    CHECK(oem_pixel == sample(b, 1) && (legacy_pixel & 3) == 0 && oem_pixel > legacy_pixel);
    free(pixels);
    free(b);
}
static void raw_array_edges(void)
{
    test_name="raw-array held contact, lift, partial contact and stale interrupt";
    for(size_t i=0;i<sizeof(fixtures)/sizeof(fixtures[0]);++i) {
        const struct fixture *f=&fixtures[i];if(!raw_array(f))continue;
        struct bus *b=calloc(1,sizeof(*b));CHECK(b);b->fixture=f;b->mode=0x50;
        struct fte3600_device_config c=config(b,1);struct fte3600_device_session *s=NULL;
        c.fte6600_image_low12 = f->chip == 0x9391 && f->raw == 0x9391;
        success(fte3600_device_create(&c,&s),s);success(fte3600_device_start(s),s);
        success(fte3600_device_arm(s),s);
        int pending=0,released=1;
        success(fte3600_device_pending(s,&pending),s);CHECK(pending);
        b->hold_finger=1;
        success(fte3600_device_irq(s),s);CHECK(status(s).raw_contact==100);
        for(unsigned j=0;j<2;++j) {
            success(fte3600_device_release_step(s,&released),s);CHECK(!released);
        }
        b->finger=0;
        success(fte3600_device_release_step(s,&released),s);CHECK(released);
        b->irq_finger=1;
        success(fte3600_device_arm(s),s);
        success(fte3600_device_pending(s,&pending),s);CHECK(!pending);
        CHECK(fte3600_device_irq(s)==FTE3600_DEVICE_NO_FRAME);
        CHECK(status(s).state==FTE3600_DEVICE_ARMED && status(s).image_sequence==1);
        b->finger=1;b->contact_percent=60;
        success(fte3600_device_irq(s),s);
        CHECK(status(s).raw_contact>=59 && status(s).raw_contact<=60);
        CHECK(status(s).image_sequence==2);
        fte3600_device_close(s);free(b);
    }
    puts("PASS raw-array held/lift, partial contact and stale interrupt on both silicon IDs and remap");
}
static void raw_reference_contamination(void)
{
    test_name="raw-array never accepts a repeatedly contaminated reference";
    for(size_t i=0;i<sizeof(fixtures)/sizeof(fixtures[0]);++i) {
        const struct fixture *f=&fixtures[i];if(!raw_array(f))continue;
        struct bus *b=calloc(1,sizeof(*b));CHECK(b);b->fixture=f;b->mode=0x50;
        struct fte3600_device_config c=config(b,1);struct fte3600_device_session *s=NULL;
        success(fte3600_device_create(&c,&s),s);success(fte3600_device_start(s),s);
        /* A touch lands after each clean centering scan, before the reference
         * scan, then lifts. Even the last retry must reject that reference. */
        b->contaminate_reference=1;
        CHECK(fte3600_device_arm(s)==FTE3600_DEVICE_CALIBRATION_ERROR);
        CHECK(status(s).state==FTE3600_DEVICE_FAULT && !status(s).image_sequence);
        fte3600_device_close(s);free(b);
    }
    puts("PASS contaminated raw references fail instead of becoming the baseline");
}
static void running_application_open(void)
{
    test_name="legacy live application fast open";
    for(size_t i=0;i<sizeof(fixtures)/sizeof(fixtures[0]);++i) {
        const struct fixture *other=&fixtures[i];
        if(other->unconfirmed_stop||other->model==FTE3600_MODEL_FW9369||is_legacy(other))continue;
        struct bus *b=calloc(1,sizeof(*b));CHECK(b);b->fixture=other;b->mode=0x50;
        b->application_probe=1;
        struct fte3600_device_config c=config(b,1);c.prefer_running_application=1;
        struct fte3600_device_session *s=NULL;
        success(fte3600_device_create(&c,&s),s);success(fte3600_device_start(s),s);
        CHECK(status(s).model==other->model&&b->next==other->count);
        fte3600_device_close(s);free(b);
    }
    for(size_t i=0;i<sizeof(fixtures)/sizeof(fixtures[0]);++i) {
        const struct fixture *f=&fixtures[i];
        if(!is_legacy(f)||f->unconfirmed_stop)continue;
        test_name=f->name;
        /* Each physical identity/version predicate must fail closed into the
         * original frozen cold-start transcript, not publish a guessed profile. */
        for(int reject=0;reject<=6;++reject) {
            struct bus *b=calloc(1,sizeof(*b));CHECK(b);b->fixture=f;b->mode=0x50;
            b->application_probe=1;b->application_reject=reject;
            struct fte3600_device_config c=config(b,1);c.prefer_running_application=1;
            struct fte3600_device_session *s=NULL;
            success(fte3600_device_create(&c,&s),s);success(fte3600_device_start(s),s);
            struct fte3600_device_status r=status(s);
            CHECK(r.model==f->model&&r.chip_id==f->chip&&r.width==f->width&&r.height==f->height&&r.startup_complete&&r.calibration_complete);
            CHECK(b->next==f->count&&b->application_reads==(unsigned)((reject==1||reject==6)?1:5)&&b->application_wakes==2);
            CHECK(!r.image_available&&!r.image_sequence);
            if(!reject)CHECK(b->calls<100&&!b->uploads);
            success(fte3600_device_arm(s),s);success(fte3600_device_irq(s),s);
            CHECK(status(s).image_available&&status(s).image_sequence==1&&b->frames==1);
            fte3600_device_close(s);free(b);
        }
        for(int missing=0;missing<=1;++missing) {
            struct bus *b=calloc(1,sizeof(*b));CHECK(b);b->fixture=f;b->application_probe=1;
            struct fte3600_device_config c=config(b,!missing);c.prefer_running_application=1;
            if(!missing)c.legacy_firmware_model=f->model==FTE3600_MODEL_FT9348?FTE3600_MODEL_FT9361:FTE3600_MODEL_FT9348;
            struct fte3600_device_session *s=NULL;success(fte3600_device_create(&c,&s),s);
            CHECK(fte3600_device_start(s)==(missing?FTE3600_DEVICE_MISSING_FIRMWARE:FTE3600_DEVICE_FIRMWARE_MISMATCH));
            CHECK(!status(s).startup_complete&&!status(s).image_available&&!b->uploads);
            fte3600_device_close(s);free(b);
        }
        struct bus *b=calloc(1,sizeof(*b));CHECK(b);b->fixture=f;b->application_probe=1;b->application_io_error=1;
        struct fte3600_device_config c=config(b,1);c.prefer_running_application=1;
        struct fte3600_device_session *s=NULL;success(fte3600_device_create(&c,&s),s);
        CHECK(fte3600_device_start(s)==FTE3600_DEVICE_PLATFORM_ERROR);
        CHECK(status(s).state==FTE3600_DEVICE_FAULT&&b->application_reads==1&&b->next==0);
        CHECK(!status(s).startup_complete&&!status(s).image_available);
        /* Explicit recovery of this fault must use the complete cold transcript. */
        b->application_io_error=0;success(fte3600_device_start(s),s);CHECK(b->next==f->count);
        fte3600_device_close(s);free(b);
    }
    puts("PASS four legacy fast-open profiles, capture, identity/version fallback, firmware binding and I/O recovery");
}
struct legacy_marker_bus {
    uint8_t marker, readback;
    unsigned settings_writes;
};

static int legacy_marker_spi(void *context, const uint8_t *tx, uint8_t *rx, size_t length)
{
    struct legacy_marker_bus *bus = context;
    CHECK(length == 5);
    if (tx[0] == 0x10 && tx[2] == 0x30)
        rx[4] = bus->marker;
    if (tx[0] == 0x11 && tx[2] == 0x30)
        bus->marker = bus->readback;
    if (tx[0] == 0x11 && (tx[2] == 0x22 || tx[2] == 0x23))
        ++bus->settings_writes;
    return 0;
}

static void legacy_marker_readback(void)
{
    test_name = "FT9361 must accept the configuration marker";
    struct legacy_marker_bus bus = {0};
    const struct fte3600_recovery_io io = {.context = &bus, .spi = legacy_marker_spi, .wait_ms = lebook_wait_ms};
    CHECK(fte3600_legacy_config(FTE3600_FT9361, &io) == FTE3600_LEGACY_IO_ERROR);
    CHECK(bus.settings_writes == 0);
    bus.readback = 0xbb;
    CHECK(fte3600_legacy_config(FTE3600_FT9361, &io) == FTE3600_LEGACY_OK);
    CHECK(bus.settings_writes == 2);
}

int main(void)
{
    /* FW9369 now requires physical contact/release event scripts. Its full
     * session path is exercised by test_fw9369_runtime using production APIs;
     * the generic bus here deliberately does not fabricate those events. */
    for(size_t i=0;i<sizeof(fixtures)/sizeof(fixtures[0]);++i) {
        if(!fixtures[i].unconfirmed_stop && fixtures[i].model!=FTE3600_MODEL_FW9369)scenario(&fixtures[i]);
    }
    legacy_marker_readback();
    fte6600_image_layout();
    fte6600_oem_image_calibration();
    fte6600_oem_fdt_calibration();
    lebook_low10_calibration();
    lebook_search_crossing();
    lebook_readiness_recovery();
    running_application_open();raw_array_edges();raw_reference_contamination();missing_firmware();incomplete_calibration();refuse_guessed_firmware();legacy_terminal_recovery_errors();puts("PASS missing/mismatched firmware; real start→arm→capture, baseline reuse, geometry, cancel, failure and recovery");return 0;
}
