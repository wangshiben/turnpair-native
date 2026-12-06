// SPDX-License-Identifier: MIT
// 自研 X11 剪贴板组件处理有大小限制的 UTF-8 文本，所用 libX11 遵循其宽松许可证。
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <signal.h>
#include <fcntl.h>
#define LIMIT 32768
static long long now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (long long)t.tv_sec*1000+t.tv_nsec/1000000; }
static int event_until(Display*d,XEvent*e,long long until) {
  while(!XPending(d)) {
    long long left=until-now_ms();if(left<=0)return 0;
    struct pollfd connection={.fd=ConnectionNumber(d),.events=POLLIN};
    int r=poll(&connection,1,left>INT_MAX?INT_MAX:(int)left);
    if(r<0&&errno==EINTR)continue;
    if(r<=0||(connection.revents&(POLLERR|POLLHUP|POLLNVAL)))return 0;
  }
  XNextEvent(d,e);return 1;
}
static int ignore_xerror(Display*d,XErrorEvent*e){(void)d;(void)e;return 0;}
static int serve(const unsigned char*text,size_t size,int ack) {
  Display*d=XOpenDisplay(NULL);if(!d){close(ack);return 2;}XSetErrorHandler(ignore_xerror);
  Window w=XCreateSimpleWindow(d,DefaultRootWindow(d),0,0,1,1,0,0,0);
  Atom clip=XInternAtom(d,"CLIPBOARD",False),utf=XInternAtom(d,"UTF8_STRING",False),targets=XInternAtom(d,"TARGETS",False),plain=XInternAtom(d,"text/plain;charset=utf-8",False);
  XSetSelectionOwner(d,clip,w,CurrentTime);XSync(d,False);
  if(XGetSelectionOwner(d,clip)!=w){close(ack);XCloseDisplay(d);return 2;}
  if(write(ack,"1",1)!=1){close(ack);XCloseDisplay(d);return 2;}close(ack);
  XEvent e;for(;;){XNextEvent(d,&e);if(e.type==SelectionClear)break;if(e.type!=SelectionRequest)continue;
    XSelectionRequestEvent*r=&e.xselectionrequest;XEvent response;memset(&response,0,sizeof(response));response.xselection.type=SelectionNotify;response.xselection.display=d;response.xselection.requestor=r->requestor;response.xselection.selection=r->selection;response.xselection.target=r->target;response.xselection.time=r->time;response.xselection.property=None;
    Atom property=r->property==None?r->target:r->property;
    if(r->selection==clip){if(r->target==targets){Atom accepted[]={targets,utf,plain};XChangeProperty(d,r->requestor,property,XA_ATOM,32,PropModeReplace,(unsigned char*)accepted,3);response.xselection.property=property;}
    else if(r->target==utf||r->target==plain){XChangeProperty(d,r->requestor,property,r->target,8,PropModeReplace,text,(int)size);response.xselection.property=property;}}
    XSendEvent(d,r->requestor,False,0,&response);XFlush(d);
  }XDestroyWindow(d,w);XCloseDisplay(d);return 0;
}
static int write_clip(void){
  unsigned char text[LIMIT+1];size_t size=fread(text,1,sizeof(text),stdin);if(size>LIMIT||ferror(stdin))return 3;
  int p[2];if(pipe(p))return 2;pid_t child=fork();if(child<0)return 2;
  if(child==0){close(p[0]);setsid();int fd=open("/dev/null",O_RDWR);if(fd>=0){dup2(fd,0);dup2(fd,1);dup2(fd,2);if(fd>2)close(fd);}return serve(text,size,p[1]);}
  close(p[1]);char ack=0;int ok=read(p[0],&ack,1)==1&&ack=='1';close(p[0]);if(!ok)waitpid(child,NULL,0);return ok?0:2;
}
static int read_clip(void){
  Display*d=XOpenDisplay(NULL);if(!d)return 2;
  Window w=XCreateSimpleWindow(d,DefaultRootWindow(d),0,0,1,1,0,0,0);XSelectInput(d,w,PropertyChangeMask);
  Atom clip=XInternAtom(d,"CLIPBOARD",False),utf=XInternAtom(d,"UTF8_STRING",False),prop=XInternAtom(d,"SHARED_DESKTOP_CLIP",False),incr=XInternAtom(d,"INCR",False);
  if(XGetSelectionOwner(d,clip)==None){XCloseDisplay(d);return 0;}
  XConvertSelection(d,clip,utf,prop,w,CurrentTime);XFlush(d);long long deadline=now_ms()+3000;XEvent e;int result=2,streaming=0;unsigned char out[LIMIT];size_t used=0;
  while(event_until(d,&e,deadline)){
    if(!streaming){if(e.type!=SelectionNotify)continue;if(e.xselection.property==None)break;}
    else if(e.type!=PropertyNotify||e.xproperty.atom!=prop||e.xproperty.state!=PropertyNewValue)continue;
    Atom actual;int format;unsigned long count,after;unsigned char*data=NULL;
    if(XGetWindowProperty(d,w,prop,0,LIMIT/4+1,True,AnyPropertyType,&actual,&format,&count,&after,&data)!=Success)break;
    if(actual==incr&&!streaming){streaming=1;XFree(data);XDeleteProperty(d,w,prop);XFlush(d);continue;}
    if(actual!=utf||format!=8||after||count>LIMIT-used){if(data)XFree(data);result=3;break;}
    if(count)memcpy(out+used,data,count);used+=count;XFree(data);XFlush(d);
    if(!streaming||count==0){result=fwrite(out,1,used,stdout)==used?0:2;break;}
  }
  XDestroyWindow(d,w);XCloseDisplay(d);return result;
}
int main(int argc,char**argv){signal(SIGPIPE,SIG_IGN);if(argc!=2)return 1;if(!strcmp(argv[1],"read"))return read_clip();if(!strcmp(argv[1],"write"))return write_clip();return 1;}
