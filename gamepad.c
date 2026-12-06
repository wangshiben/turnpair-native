// SPDX-License-Identifier: MIT
// 通过继承的管道接收固定格式的 Xbox 输入报告，无需监听端口或执行 shell 命令。
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <string.h>
static unsigned int digital_state(const unsigned char *p){return (unsigned int)(p[0]|(p[1]<<8))|(p[2]>30?0x10000u:0)|(p[3]>30?0x20000u:0);}
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wchar.h>
#include <xinput.h>
typedef struct { USHORT buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; } XboxReport;
_Static_assert(sizeof(XboxReport)==12,"Xbox input report must contain exactly 12 bytes");
typedef void *(*AllocFn)(void);
typedef void (*FreeFn)(void *);
typedef unsigned int (*ConnectFn)(void *);
typedef void (*DisconnectFn)(void *);
typedef unsigned int (*TargetFn)(void *, void *);
typedef unsigned int (*UpdateFn)(void *, void *, XboxReport);
typedef unsigned int (*IndexFn)(void *, void *, PULONG);
typedef void (CALLBACK *NotificationFn)(void *, void *, UCHAR, UCHAR, UCHAR, LPVOID);
typedef unsigned int (*RegisterNotificationFn)(void *, void *, NotificationFn, LPVOID);
typedef void (*UnregisterNotificationFn)(void *);
typedef DWORD (WINAPI *XInputFn)(DWORD, XINPUT_STATE *);
static void *client, *target;
static HMODULE library;
static HMODULE xinput_library;
static IndexFn get_index;
static XInputFn get_state;
static UpdateFn update;
static TargetFn remove_target;
static DisconnectFn disconnect_client;
static FreeFn free_target, free_client;
static RegisterNotificationFn register_notification;
static UnregisterNotificationFn unregister_notification;
static int rumble_registered;
static void output(const char *s) { DWORD n; WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),s,(DWORD)lstrlenA(s),&n,NULL); }
static unsigned long long milliseconds(void) { return GetTickCount64(); }
static void wait_input(void){Sleep(1);}
static void CALLBACK rumble_notification(void *vigem, void *vigem_target, UCHAR large, UCHAR small, UCHAR led, LPVOID user_data) {
    (void)vigem; (void)vigem_target; (void)led; (void)user_data;
    static UCHAR previous_large = 0, previous_small = 0;
    static unsigned long long previous_at = 0;
    unsigned long long now = milliseconds();
    // ViGEm 可能频繁重复发送相同报告。浏览器会让振动持续 250 毫秒，因此无需逐个转发重复报告。
    if (large == previous_large && small == previous_small && now - previous_at < 50) return;
    previous_large = large; previous_small = small; previous_at = now;
    char text[160];
    _snprintf_s(text, sizeof(text), _TRUNCATE,
        "{\"type\":\"rumble\",\"large\":%u,\"small\":%u,\"durationMs\":%u}\n",
        (unsigned int)large, (unsigned int)small, (large || small) ? 250u : 80u);
    output(text);
}
static int initialize(void) {
    WCHAR path[32768]; DWORD length=GetModuleFileNameW(NULL,path,32768);
    if (!length || length>=32750) return 1;
    WCHAR *slash=wcsrchr(path,L'\\'); if(!slash)return 1;
    lstrcpyW(slash+1,L"ViGEmClient.dll");
    library=LoadLibraryExW(path,NULL,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!library){output("{\"type\":\"error\",\"code\":\"client_missing\",\"message\":\"ViGEmClient.dll could not be loaded\"}\n");return 1;}
#define LOAD(variable, type, name) variable=(type)(void *)GetProcAddress(library,name); if(!variable)return 1
    AllocFn alloc_client,alloc_target; ConnectFn connect_client; TargetFn add_target;
    LOAD(alloc_client,AllocFn,"vigem_alloc"); LOAD(free_client,FreeFn,"vigem_free");
    LOAD(connect_client,ConnectFn,"vigem_connect"); LOAD(disconnect_client,DisconnectFn,"vigem_disconnect");
    LOAD(alloc_target,AllocFn,"vigem_target_x360_alloc"); LOAD(free_target,FreeFn,"vigem_target_free");
    LOAD(add_target,TargetFn,"vigem_target_add"); LOAD(remove_target,TargetFn,"vigem_target_remove");
    LOAD(update,UpdateFn,"vigem_target_x360_update");
    client=alloc_client();
    if(!client || connect_client(client)!=0x20000000){output("{\"type\":\"error\",\"code\":\"driver_missing\",\"message\":\"Install ViGEmBus 1.22 on the controlled Windows computer\"}\n");return 1;}
    target=alloc_target();
    if(!target || add_target(client,target)!=0x20000000){output("{\"type\":\"error\",\"code\":\"target_failed\",\"message\":\"Could not attach virtual Xbox controller\"}\n");return 1;}
    register_notification=(RegisterNotificationFn)(void *)GetProcAddress(library,"vigem_target_x360_register_notification");
    unregister_notification=(UnregisterNotificationFn)(void *)GetProcAddress(library,"vigem_target_x360_unregister_notification");
    if(register_notification&&unregister_notification&&register_notification(client,target,rumble_notification,NULL)==0x20000000) rumble_registered=1;
    get_index=(IndexFn)(void *)GetProcAddress(library,"vigem_target_x360_get_user_index");
    xinput_library=LoadLibraryExW(L"xinput1_4.dll",NULL,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(xinput_library)get_state=(XInputFn)(void *)GetProcAddress(xinput_library,"XInputGetState");
    return 0;
}
static int apply(const unsigned char *data) { XboxReport report; CopyMemory(&report,data,12); return update(client,target,report)==0x20000000?0:1; }
static void sample(const unsigned char *data,unsigned long reports) {
    char text[384];ULONG index=0;XINPUT_STATE state;unsigned int buttons=data[0]|(data[1]<<8);
    if(get_index&&get_state&&get_index(client,target,&index)==0x20000000&&index<4&&get_state(index,&state)==ERROR_SUCCESS){
        snprintf(text,sizeof(text),"{\"type\":\"sample\",\"reports\":%lu,\"receivedButtons\":%u,\"receivedTriggers\":[%u,%u],\"xinputIndex\":%lu,\"xinputButtons\":%u,\"xinputTriggers\":[%u,%u]}\n",
            reports,buttons,(unsigned int)data[2],(unsigned int)data[3],index,(unsigned int)state.Gamepad.wButtons,(unsigned int)state.Gamepad.bLeftTrigger,(unsigned int)state.Gamepad.bRightTrigger);
    }else{
        snprintf(text,sizeof(text),"{\"type\":\"sample\",\"reports\":%lu,\"receivedButtons\":%u,\"receivedTriggers\":[%u,%u]}\n",reports,buttons,(unsigned int)data[2],(unsigned int)data[3]);
    }
    output(text);
}
static int read_input(unsigned char *data, int capacity) {
    DWORD available=0,received=0;
    if(!PeekNamedPipe(GetStdHandle(STD_INPUT_HANDLE),NULL,0,NULL,&available,NULL))return -1;
    if(!available){Sleep(4);return 0;}
    if(!ReadFile(GetStdHandle(STD_INPUT_HANDLE),data,(DWORD)(capacity<(int)available?capacity:(int)available),&received,NULL))return -1;
    return (int)received;
}
static void cleanup(void) {
    if(target){if(rumble_registered&&unregister_notification)unregister_notification(target);rumble_registered=0;remove_target(client,target);free_target(target);}
    if(client){disconnect_client(client);free_client(client);} if(library)FreeLibrary(library);
    if(xinput_library)FreeLibrary(xinput_library);
}
#else
#include <linux/uinput.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <time.h>
#include <string.h>
#include <stdint.h>
static int device=-1;
static void output(const char *s) { ssize_t n=write(STDOUT_FILENO,s,strlen(s)); if(n<0)return; }
static unsigned long long milliseconds(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (unsigned long long)t.tv_sec*1000+t.tv_nsec/1000000; }
static void wait_input(void){struct timespec t={0,1000000};nanosleep(&t,NULL);}
static int event(int type,int code,int value){struct input_event e;memset(&e,0,sizeof(e));e.type=(uint16_t)type;e.code=(uint16_t)code;e.value=value;return write(device,&e,sizeof(e))==(ssize_t)sizeof(e)?0:1;}
static int initialize(void) {
    device=open("/dev/uinput",O_WRONLY|O_NONBLOCK);
    if(device<0){output("{\"type\":\"error\",\"code\":\"uinput_missing\",\"message\":\"Load uinput and grant the Agent access to /dev/uinput\"}\n");return 1;}
    if(ioctl(device,UI_SET_EVBIT,EV_KEY)<0 || ioctl(device,UI_SET_EVBIT,EV_ABS)<0)return 1;
    const int keys[]={BTN_SOUTH,BTN_EAST,BTN_NORTH,BTN_WEST,BTN_TL,BTN_TR,BTN_SELECT,BTN_START,BTN_THUMBL,BTN_THUMBR,BTN_MODE};
    for(unsigned int i=0;i<sizeof(keys)/sizeof(keys[0]);i++)if(ioctl(device,UI_SET_KEYBIT,keys[i])<0)return 1;
    const int axes[]={ABS_X,ABS_Y,ABS_RX,ABS_RY,ABS_Z,ABS_RZ,ABS_HAT0X,ABS_HAT0Y};
    for(unsigned int i=0;i<sizeof(axes)/sizeof(axes[0]);i++){
        if(ioctl(device,UI_SET_ABSBIT,axes[i])<0)return 1;
        struct uinput_abs_setup a;memset(&a,0,sizeof(a));a.code=(uint16_t)axes[i];
        a.absinfo.minimum=i<4?-32768:i<6?0:-1;a.absinfo.maximum=i<4?32767:i<6?255:1;
        if(ioctl(device,UI_ABS_SETUP,&a)<0)return 1;
    }
    struct uinput_setup setup;memset(&setup,0,sizeof(setup));
    setup.id.bustype=BUS_USB;setup.id.vendor=0x045e;setup.id.product=0x028e;setup.id.version=0x0114;
    strcpy(setup.name,"Shared Desktop Xbox Controller");
    return ioctl(device,UI_DEV_SETUP,&setup)<0 || ioctl(device,UI_DEV_CREATE)<0;
}
static int signed_word(const unsigned char *p){int n=p[0]|(p[1]<<8);return n>=32768?n-65536:n;}
static int invert(int n){return n==-32768?32767:-n;}
static int apply(const unsigned char *data) {
    const int masks[]={0x1000,0x2000,0x8000,0x4000,0x100,0x200,0x20,0x10,0x40,0x80,0x400};
    const int keys[]={BTN_SOUTH,BTN_EAST,BTN_NORTH,BTN_WEST,BTN_TL,BTN_TR,BTN_SELECT,BTN_START,BTN_THUMBL,BTN_THUMBR,BTN_MODE};
    int buttons=data[0]|(data[1]<<8),failed=0;
    for(unsigned int i=0;i<sizeof(keys)/sizeof(keys[0]);i++)failed|=event(EV_KEY,keys[i],!!(buttons&masks[i]));
    failed|=event(EV_ABS,ABS_X,signed_word(data+4));failed|=event(EV_ABS,ABS_Y,invert(signed_word(data+6)));
    failed|=event(EV_ABS,ABS_RX,signed_word(data+8));failed|=event(EV_ABS,ABS_RY,invert(signed_word(data+10)));
    failed|=event(EV_ABS,ABS_Z,data[2]);failed|=event(EV_ABS,ABS_RZ,data[3]);
    failed|=event(EV_ABS,ABS_HAT0X,!!(buttons&8)-!!(buttons&4));failed|=event(EV_ABS,ABS_HAT0Y,!!(buttons&2)-!!(buttons&1));
    return failed|event(EV_SYN,SYN_REPORT,0);
}
static int read_input(unsigned char *data,int capacity){struct pollfd p={STDIN_FILENO,POLLIN,0};int result=poll(&p,1,10);if(result<0)return -1;if(!result)return 0;return (int)read(STDIN_FILENO,data,(size_t)capacity);}
static void sample(const unsigned char *data,unsigned long reports){char text[192];snprintf(text,sizeof(text),"{\"type\":\"sample\",\"reports\":%lu,\"receivedButtons\":%u,\"receivedTriggers\":[%u,%u]}\n",reports,(unsigned int)(data[0]|(data[1]<<8)),(unsigned int)data[2],(unsigned int)data[3]);output(text);}
static void cleanup(void){if(device>=0){ioctl(device,UI_DEV_DESTROY);close(device);}}
#endif

// 可选诊断使用单调时钟并分批发送，限制每批大小，避免为每份报告调用控制台 RPC。
static unsigned long trace_sequence=0,trace_applied=0;
static unsigned long long trace_until=0;
static char trace_text[7500];static int trace_used=0,trace_count=0;
static double trace_last_flush=0;
static double trace_clock(void){
#ifdef _WIN32
    LARGE_INTEGER now,frequency;QueryPerformanceCounter(&now);QueryPerformanceFrequency(&frequency);
    return (double)now.QuadPart*1000.0/(double)frequency.QuadPart;
#else
    struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (double)t.tv_sec*1000.0+(double)t.tv_nsec/1000000.0;
#endif
}
static void trace_flush(void){
    if(!trace_count)return;
    trace_used+=snprintf(trace_text+trace_used,sizeof(trace_text)-(size_t)trace_used,"]}\n");
    output(trace_text);trace_count=0;trace_used=0;trace_last_flush=trace_clock();
}
static int trace_word(const unsigned char *p){int n=p[0]|(p[1]<<8);return n>=32768?n-65536:n;}
static void trace_report(const char *event,const unsigned char *data,unsigned long sequence,int index,int connected,int target_slot){
    if(milliseconds()>=trace_until)return;
    if(trace_count>=16||trace_used>6500)trace_flush();
    if(!trace_count)trace_used=snprintf(trace_text,sizeof(trace_text),"{\"type\":\"trace\",\"events\":[");
    trace_used+=snprintf(trace_text+trace_used,sizeof(trace_text)-(size_t)trace_used,
        "%s{\"event\":\"%s\",\"t\":%.3f,\"sequence\":%lu,\"index\":%d,\"connected\":%d,\"targetIndex\":%d,\"buttons\":%u,\"triggers\":[%u,%u],\"sticks\":[%d,%d,%d,%d]}",
        trace_count?",":"",event,trace_clock(),sequence,index,connected,target_slot,(unsigned int)(data[0]|(data[1]<<8)),
        (unsigned int)data[2],(unsigned int)data[3],trace_word(data+4),trace_word(data+6),trace_word(data+8),trace_word(data+10));
    trace_count++;
}
static void trace_poll(void){
#ifdef _WIN32
    static double previous=0,last_heartbeat=0,max_gap=0,last_index=0;static unsigned long polls=0;
    static int connected[4]={-1,-1,-1,-1},target_slot=-1;static unsigned char previous_data[4][12];
    double now=trace_clock();
    if(milliseconds()<trace_until&&now-previous>=4){
        if(previous&&now-previous>max_gap)max_gap=now-previous;
        previous=now;polls++;
        if(now-last_index>=500){ULONG index=0;target_slot=get_index&&get_index(client,target,&index)==0x20000000&&index<4?(int)index:-1;last_index=now;}
        if(get_state)for(int i=0;i<4;i++){
            XINPUT_STATE state;memset(&state,0,sizeof(state));int ok=get_state((DWORD)i,&state)==ERROR_SUCCESS;
            unsigned char *data=(unsigned char *)&state.Gamepad;
            if(ok!=connected[i]||(ok&&memcmp(previous_data[i],data,12))||now-last_heartbeat>=500){
                trace_report("xinput",data,trace_applied,i,ok,target_slot);connected[i]=ok;memcpy(previous_data[i],data,12);
            }
        }
        if(now-last_heartbeat>=500){
            // 轮询摘要仅供诊断，与手柄输入状态分开传输。
            char text[320];trace_flush();FILETIME wall;ULARGE_INTEGER wall_value;
            GetSystemTimeAsFileTime(&wall);wall_value.LowPart=wall.dwLowDateTime;wall_value.HighPart=wall.dwHighDateTime;
            snprintf(text,sizeof(text),"{\"type\":\"trace\",\"events\":[{\"event\":\"poll\",\"t\":%.3f,\"wall\":%llu,\"polls\":%lu,\"maxGap\":%.3f,\"targetIndex\":%d,\"available\":%d}]}\n",trace_clock(),(unsigned long long)(wall_value.QuadPart/10000-11644473600000ULL),polls,max_gap,target_slot,get_state!=NULL);
            output(text);last_heartbeat=now;polls=0;max_gap=0;
        }
    }
#endif
    if(trace_count&&trace_clock()-trace_last_flush>=250)trace_flush();
}

static int run(void) {
    if(initialize()){output("{\"type\":\"error\",\"code\":\"initialization_failed\",\"message\":\"Virtual controller could not be initialized\"}\n");cleanup();return 1;}
    unsigned char neutral[12]={0},current[12]={0},buffer[16];int used=0,zeroed=1,stopped=0,noted=0,exit_code=0;
    const char *reason="input-pipe-closed";
    apply(neutral);output("{\"type\":\"ready\"}\n");
    unsigned long long last=milliseconds(),last_sample=last,last_apply=last;unsigned long reports=0;
    while(!stopped){
        trace_poll();
        int count=used<16?read_input(buffer+used,16-used):0;
        if(count<0)break;
#ifndef _WIN32
        if(count==0){struct pollfd p={STDIN_FILENO,POLLHUP,0};if(poll(&p,1,0)>0&&(p.revents&POLLHUP))break;}
#endif
        used+=count;
        if(used==16){
            if(buffer[0]!=0x47||buffer[1]!=0x50||buffer[2]!=1){reason="invalid-packet";exit_code=1;break;}
            if(buffer[3]==2){reason="stop-command";stopped=1;break;}
            if(buffer[3]==3){
                unsigned long remaining=(unsigned long)buffer[8]|((unsigned long)buffer[9]<<8)|((unsigned long)buffer[10]<<16)|((unsigned long)buffer[11]<<24);
                trace_sequence=(unsigned long)buffer[4]|((unsigned long)buffer[5]<<8)|((unsigned long)buffer[6]<<16)|((unsigned long)buffer[7]<<24);
                trace_until=milliseconds()+(remaining>7200000?7200000:remaining);used=0;noted=0;continue;
            }
            if(buffer[3]==1&&!noted){trace_report("receive",buffer+4,trace_sequence,-1,1,-1);noted=1;}
            // 网络或 Agent 突发传送时，须保留两次 60 Hz XInput 轮询之间各次按键变化。只有模拟轴变化时无需等待。
            if(buffer[3]==1&&digital_state(current)!=digital_state(buffer+4)&&milliseconds()-last_apply<17){wait_input();continue;}
            if(buffer[3]!=1){reason="invalid-packet";exit_code=1;break;}
            if(apply(buffer+4)){reason="submit-failed";exit_code=1;break;}
            trace_applied=trace_sequence;trace_report("apply",buffer+4,trace_applied,-1,1,-1);
            memcpy(current,buffer+4,12);reports++;last_apply=milliseconds();
            used=0;noted=0;last=milliseconds();zeroed=0;
        }
        unsigned long long elapsed=milliseconds()-last;
        // 在 250 毫秒输入心跳之外预留有限的网络抖动时间。实际松键和显式暂停仍立即提交。
        if(elapsed>2500&&!zeroed){
            apply(neutral);trace_report("idle-neutral",neutral,trace_applied,-1,1,-1);zeroed=1;
            char text[160];snprintf(text,sizeof(text),"{\"type\":\"idle\",\"idleMs\":%llu,\"reports\":%lu}\n",elapsed,reports);output(text);
        }
        if(elapsed>5000){reason="idle-timeout";break;}
        if(milliseconds()-last_sample>=500){sample(current,reports);last_sample=milliseconds();}
    }
    apply(neutral);trace_report("exit-neutral",neutral,trace_applied,-1,1,-1);trace_flush();cleanup();
    char closed[192];snprintf(closed,sizeof(closed),"{\"type\":\"closed\",\"reason\":\"%s\",\"idleMs\":%llu,\"reports\":%lu}\n",reason,milliseconds()-last,reports);output(closed);return exit_code;
}
#ifdef _WIN32
int WINAPI WinMain(HINSTANCE instance,HINSTANCE previous,LPSTR arguments,int show){(void)instance;(void)previous;(void)arguments;(void)show;return run();}
#else
int main(void){return run();}
#endif
