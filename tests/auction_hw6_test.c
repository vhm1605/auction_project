#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

/* Independent black-box tester: HW6 topology, auction_project main wire protocol. */
#define CAP 16384
#define THREADS 10
#define PER_THREAD 16
#define REQUESTS 10
#define MANY 64
static int port, timeout_ms=10000;
static char tag[80];
static const char *HELP_REPLY="200 OK HELP REGISTER LOGIN LOGOUT CREATE_ROOM LIST_ROOMS JOIN_ROOM LEAVE_ROOM ADD_ITEM LIST_ITEMS WITHDRAW_ITEM BID BUY_NOW HELP EXIT";
static atomic_int passed, failed, serial;
static pthread_mutex_t print_lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t race_lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t race_cv=PTHREAD_COND_INITIALIZER;
static int race_go;
static pthread_barrier_t load_barrier;
typedef struct { int fd; size_t n; char buf[CAP]; } Peer;
static void result(int ok,const char *label,const char *detail){
    atomic_fetch_add(ok?&passed:&failed,1);
    pthread_mutex_lock(&print_lock);
    if(!ok || strncmp(label,"load/",5)) printf("[%s] %s%s%s\n",ok?"PASS":"FAIL",label,detail?": ":"",detail?detail:"");
    pthread_mutex_unlock(&print_lock);
}
static long long nowms(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (long long)t.tv_sec*1000+t.tv_nsec/1000000;}
static void closepeer(Peer *p){if(p->fd>=0)close(p->fd);p->fd=-1;p->n=0;}
static int sendraw(Peer *p,const char *s){size_t n=strlen(s);while(n){ssize_t k=send(p->fd,s,n,0);if(k<0&&errno==EINTR)continue;if(k<=0)return 0;s+=k;n-=(size_t)k;}return 1;}
static int sendcmd(Peer *p,const char *s){char b[CAP];int n=snprintf(b,sizeof b,"%s\r\n",s);return n>=0&&(size_t)n<sizeof b&&sendraw(p,b);}
/* 1 complete CRLF line, 0 timeout, -1 EOF, -2 transport/framing error. */
static int line(Peer *p,char *out,long long end){
    for(;;){
        for(size_t i=0;i<p->n;i++)if(p->buf[i]=='\n'){
            if(!i||p->buf[i-1]!='\r')return -2;
            for(size_t j=0;j+1<i;j++)if((unsigned char)p->buf[j]<32||(unsigned char)p->buf[j]>126)return -2;
            memcpy(out,p->buf,i-1);out[i-1]=0;memmove(p->buf,p->buf+i+1,p->n-i-1);p->n-=i+1;return 1;
        }
        if(p->n==CAP)return -2;
        long long rem=end-nowms(); if(rem<=0)return 0;
        struct pollfd f={p->fd,POLLIN,0};int r=poll(&f,1,(int)rem);if(r<0&&errno==EINTR)continue;if(r<=0)return r? -2:0;
        ssize_t k=recv(p->fd,p->buf+p->n,CAP-p->n,0);if(k<0&&errno==EINTR)continue;if(k<0)return -2;if(!k)return -1;p->n+=(size_t)k;
    }
}
static int prefix(const char *s,const char *v){size_t n=strlen(v);return !strncmp(s,v,n)&&(s[n]==0||s[n]==' ');}
static int expect(Peer *p,const char *v,int exact,const char *label,int skip_events,char *out){
    char b[CAP];long long end=nowms()+timeout_ms;
    for(;;){int r=line(p,b,end);if(r!=1){result(0,label,r==0?"timeout":r==-1?"unexpected EOF":"socket/framing error");return 0;}
        if(exact?!strcmp(b,v):prefix(b,v)){if(out)strcpy(out,b);result(1,label,NULL);return 1;}
        if(skip_events&&b[0]=='1')continue;
        char detail[1024];snprintf(detail,sizeof detail,"expected %.400s | got %.400s",v,b);result(0,label,detail);return 0;
    }
}
static int req(Peer *p,const char *cmd,const char *v,int exact,const char *label,char *out){if(!sendcmd(p,cmd)){result(0,label,"send failed");return 0;}return expect(p,v,exact,label,1,out);}
static int openpeer(Peer *p,const char *label){memset(p,0,sizeof *p);p->fd=socket(AF_INET,SOCK_STREAM,0);if(p->fd<0){result(0,label,"socket");return 0;}
    struct timeval tv={timeout_ms/1000,(timeout_ms%1000)*1000};setsockopt(p->fd,SOL_SOCKET,SO_SNDTIMEO,&tv,sizeof tv);
    struct sockaddr_in a={0};a.sin_family=AF_INET;a.sin_port=htons((unsigned short)port);a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    if(connect(p->fd,(struct sockaddr*)&a,sizeof a)<0){result(0,label,strerror(errno));closepeer(p);return 0;}
    if(!expect(p,"100 CONNECTED",0,label,0,NULL)){closepeer(p);return 0;}return 1;
}
static int newuser(Peer *p,char *u,const char *label){char cmd[256],exp[256];snprintf(u,100,"%s_%d",tag,atomic_fetch_add(&serial,1));snprintf(cmd,sizeof cmd,"REGISTER %s TestPass123",u);snprintf(exp,sizeof exp,"200 OK REGISTER %s",u);if(!req(p,cmd,exp,1,label,NULL))return 0;snprintf(cmd,sizeof cmd,"LOGIN %s TestPass123",u);snprintf(exp,sizeof exp,"200 OK LOGIN %s",u);return req(p,cmd,exp,1,label,NULL);}
static int eofcheck(Peer *p,const char *label){char b[CAP];int r=line(p,b,nowms()+timeout_ms);result(r==-1,label,r==-1?NULL:"expected EOF");return r==-1;}
#define NEED(x) do{if(!(x)){result(0,"case aborted",#x);goto done;}}while(0)
#define R(p,c,e,l) req(p,c,e,1,l,NULL)
#define E(p,e,l) expect(p,e,1,l,0,NULL)
static void basic(void){
    Peer a={.fd=-1},b={.fd=-1},c={.fd=-1},bad={.fd=-1};char ua[100],ub[100],uc[100],cmd[512],exp[512],reply[CAP];int room,i1,i2,i3,count,active;
    puts("\n=== Connection / Sequence / Syntax / Function / Stream ===");
    NEED(openpeer(&a,"connection"));
    NEED(R(&a,"LIST_ROOMS","401 AUTH_ERROR \"Log in first\"","sequence/list before login"));
    NEED(R(&a,"LOGOUT","401 AUTH_ERROR \"Log in first\"","sequence/logout before login"));
    const char *syntax[]={"UNKNOWN","REGISTER a"," LOGIN a b","HELP ","HELP  x","CREATE_ROOM \"unterminated","BID 1","BUY_NOW",""};
    for(size_t k=0;k<sizeof syntax/sizeof *syntax;k++)NEED(R(&a,syntax[k],"400 INVALID_REQUEST \"Invalid command or argument count\"","syntax"));
    NEED(R(&a,"REGISTER \"a b\" pass","422 INVALID_DATA \"Invalid account format\"","invalid account"));
    NEED(sendraw(&a,"HELP\r\nHELP\r\nHELP\r\n"));
    for(int k=0;k<3;k++)NEED(expect(&a,HELP_REPLY,1,"stream/coalescing",0,NULL));
    NEED(sendraw(&a,"HE"));int r=line(&a,reply,nowms()+200);result(r==0,"stream/incomplete command",r==0?NULL:"unexpected response");NEED(r==0);
    NEED(sendraw(&a,"LP\r"));r=line(&a,reply,nowms()+200);result(r==0,"stream/CR without LF",r==0?NULL:"unexpected response");NEED(r==0);
    NEED(sendraw(&a,"\n"));NEED(expect(&a,HELP_REPLY,1,"stream/fragmented CRLF",0,NULL));
    NEED(openpeer(&bad,"connection/bare LF"));NEED(sendraw(&bad,"HELP\nHELP\r\n"));NEED(E(&bad,"400 INVALID_REQUEST \"Invalid line ending\"","framing/bare LF"));NEED(eofcheck(&bad,"framing/close"));closepeer(&bad);
    NEED(openpeer(&bad,"connection/bad CR"));NEED(sendraw(&bad,"HELP\rX\n"));NEED(E(&bad,"400 INVALID_REQUEST \"Invalid message\"","framing/bad CR"));NEED(eofcheck(&bad,"framing/close"));closepeer(&bad);
    NEED(newuser(&a,ua,"register/login seller"));NEED(openpeer(&b,"connection/buyer"));NEED(newuser(&b,ub,"register/login buyer"));NEED(openpeer(&c,"connection/third"));NEED(newuser(&c,uc,"register/login third"));
    NEED(openpeer(&bad,"connection/duplicate"));snprintf(cmd,sizeof cmd,"REGISTER %s TestPass123",ua);NEED(R(&bad,cmd,"401 AUTH_ERROR \"Account already exists\"","duplicate register"));snprintf(cmd,sizeof cmd,"LOGIN %s WrongPass",ua);NEED(R(&bad,cmd,"401 AUTH_ERROR \"Invalid username or password\"","wrong password"));snprintf(cmd,sizeof cmd,"LOGIN %s TestPass123",ua);NEED(R(&bad,cmd,"401 AUTH_ERROR \"Account already logged in elsewhere\"","duplicate session"));closepeer(&bad);
    NEED(R(&a,"LIST_ITEMS","409 INVALID_STATE \"Not in a room\"","sequence/no room"));
    snprintf(cmd,sizeof cmd,"CREATE_ROOM %s",tag);NEED(req(&a,cmd,"200 OK CREATE_ROOM",0,"create room",reply));NEED(sscanf(reply,"200 OK CREATE_ROOM %d",&room)==1);
    NEED(req(&b,"LIST_ROOMS","200 OK LIST_ROOMS",0,"list rooms",reply));NEED(sscanf(reply,"200 OK LIST_ROOMS %d",&count)==1&&count>=1);int found=0;for(int j=0;j<count;j++){NEED(expect(&b,"201 ROOM_DATA LIST_ROOMS",0,"room data",1,reply));int id;if(sscanf(reply,"201 ROOM_DATA LIST_ROOMS %d",&id)==1&&id==room)found=1;}result(found,"created room in list",NULL);NEED(found);
    snprintf(cmd,sizeof cmd,"JOIN_ROOM %d",room);snprintf(exp,sizeof exp,"200 OK JOIN_ROOM %d %s",room,tag);NEED(R(&b,cmd,exp,"join buyer"));snprintf(exp,sizeof exp,"111 MEMBER_EVENT %d JOIN %s",room,ub);NEED(expect(&a,exp,1,"broadcast join",1,NULL));
    NEED(R(&b,cmd,"409 INVALID_STATE \"Already in a room\"","join twice"));NEED(R(&b,"ADD_ITEM X Y 100000 200000","403 FORBIDDEN \"Only the room owner can add items\"","add permission"));
    NEED(R(&a,"ADD_ITEM X Y 100000 110000","422 INVALID_DATA \"Invalid price\"","invalid price"));
    NEED(req(&a,"ADD_ITEM \"Laptop Pro\" New 100000 200000","200 OK ADD_ITEM",0,"add active",reply));NEED(sscanf(reply,"200 OK ADD_ITEM %d",&i1)==1);
    snprintf(exp,sizeof exp,"113 ITEM_EVENT %d ADD %d \"Laptop Pro\"",room,i1);NEED(E(&a,exp,"item add broadcast/order"));snprintf(exp,sizeof exp,"110 ITEM_STARTED %d %d \"Laptop Pro\" New 100000 200000",room,i1);NEED(E(&a,exp,"auto start"));
    NEED(req(&a,"ADD_ITEM Phone New 50000 90000","200 OK ADD_ITEM",0,"add queued",reply));NEED(sscanf(reply,"200 OK ADD_ITEM %d",&i2)==1);snprintf(exp,sizeof exp,"113 ITEM_EVENT %d ADD %d Phone",room,i2);NEED(E(&a,exp,"queued broadcast"));
    snprintf(cmd,sizeof cmd,"WITHDRAW_ITEM %d",i1);NEED(R(&a,cmd,"409 INVALID_STATE \"Item is not queued\"","cannot withdraw active"));snprintf(cmd,sizeof cmd,"WITHDRAW_ITEM %d",i2);NEED(R(&b,cmd,"403 FORBIDDEN \"Only the room owner can withdraw items\"","withdraw permission"));snprintf(exp,sizeof exp,"200 OK WITHDRAW_ITEM %d",i2);NEED(R(&a,cmd,exp,"withdraw queued"));snprintf(exp,sizeof exp,"113 ITEM_EVENT %d WITHDRAW %d",room,i2);NEED(E(&a,exp,"withdraw broadcast"));
    NEED(req(&a,"ADD_ITEM Mouse USB 10000 50000","200 OK ADD_ITEM",0,"add next FIFO",reply));NEED(sscanf(reply,"200 OK ADD_ITEM %d",&i3)==1);snprintf(exp,sizeof exp,"113 ITEM_EVENT %d ADD %d Mouse",room,i3);NEED(E(&a,exp,"next item broadcast"));
    NEED(req(&b,"LIST_ITEMS","200 OK LIST_ITEMS",0,"list items",reply));NEED(sscanf(reply,"200 OK LIST_ITEMS %d ACTIVE=%d",&count,&active)==2&&count==3&&active==i1);for(int j=0;j<count;j++)NEED(expect(&b,"202 ITEM_DATA LIST_ITEMS",0,"item data",1,NULL));
    snprintf(cmd,sizeof cmd,"BID %d 110000",i1);NEED(R(&a,cmd,"403 FORBIDDEN \"The seller cannot bid on their own item\"","seller bid"));snprintf(cmd,sizeof cmd,"BUY_NOW %d",i1);NEED(R(&a,cmd,"403 FORBIDDEN \"The seller cannot buy their own item\"","seller buy"));snprintf(cmd,sizeof cmd,"BID %d 105000",i1);NEED(R(&b,cmd,"422 INVALID_DATA \"Invalid bid amount\"","bid too small"));snprintf(cmd,sizeof cmd,"BID %d 200000",i1);NEED(R(&b,cmd,"422 INVALID_DATA \"Invalid bid amount\"","bid at buy-now"));
    snprintf(cmd,sizeof cmd,"BID %d 110000",i1);snprintf(exp,sizeof exp,"200 OK BID %d 110000",i1);NEED(R(&b,cmd,exp,"valid bid"));snprintf(exp,sizeof exp,"120 NEW_BID %d %d %s 110000",room,i1,ub);NEED(E(&a,exp,"bid broadcast"));
    /* Run server with normal timer for this case. No dependence on timer speed. */
    snprintf(cmd,sizeof cmd,"BUY_NOW %d",i1);snprintf(exp,sizeof exp,"200 OK BUY_NOW %d 200000",i1);NEED(R(&b,cmd,exp,"buy after bid"));snprintf(exp,sizeof exp,"130 ITEM_SOLD %d %d %s 200000 BUY_NOW",room,i1,ub);NEED(E(&a,exp,"sold broadcast"));snprintf(exp,sizeof exp,"110 ITEM_STARTED %d %d Mouse USB 10000 50000",room,i3);NEED(E(&a,exp,"FIFO next"));
    NEED(R(&b,cmd,"409 INVALID_STATE \"Active item changed\"","stale item ID"));snprintf(cmd,sizeof cmd,"BUY_NOW %d",i3);snprintf(exp,sizeof exp,"200 OK BUY_NOW %d 50000",i3);NEED(R(&b,cmd,exp,"buy without bid"));snprintf(exp,sizeof exp,"130 ITEM_SOLD %d %d %s 50000 BUY_NOW",room,i3,ub);NEED(E(&a,exp,"second sold broadcast"));snprintf(exp,sizeof exp,"131 QUEUE_EMPTY %d",room);NEED(E(&a,exp,"queue empty"));NEED(R(&b,cmd,"409 INVALID_STATE \"No active item\"","no active item"));
    NEED(R(&b,"LEAVE_ROOM","200 OK LEAVE_ROOM","leave room"));snprintf(exp,sizeof exp,"111 MEMBER_EVENT %d LEAVE %s",room,ub);NEED(E(&a,exp,"leave broadcast"));NEED(R(&b,"LOGOUT","200 OK LOGOUT","logout"));NEED(R(&b,"LIST_ROOMS","401 AUTH_ERROR \"Log in first\"","after logout"));
    NEED(R(&b,"EXIT","200 OK EXIT","exit"));NEED(eofcheck(&b,"exit closes"));closepeer(&b);
    /* Abrupt disconnect releases session: observe LEAVE before re-login. */
    snprintf(cmd,sizeof cmd,"JOIN_ROOM %d",room);NEED(req(&c,cmd,"200 OK JOIN_ROOM",0,"join third",NULL));snprintf(exp,sizeof exp,"111 MEMBER_EVENT %d JOIN %s",room,uc);NEED(E(&a,exp,"third join broadcast"));closepeer(&c);snprintf(exp,sizeof exp,"111 MEMBER_EVENT %d LEAVE %s",room,uc);NEED(E(&a,exp,"disconnect cleanup"));NEED(openpeer(&c,"reconnect"));snprintf(cmd,sizeof cmd,"LOGIN %s TestPass123",uc);snprintf(exp,sizeof exp,"200 OK LOGIN %s",uc);NEED(R(&c,cmd,exp,"session released"));
    NEED(R(&c,"EXIT","200 OK EXIT","third exit"));NEED(eofcheck(&c,"third EOF"));
done: closepeer(&a);closepeer(&b);closepeer(&c);closepeer(&bad);
}
static int list_rooms(Peer *p){char b[CAP];int count; if(!req(p,"LIST_ROOMS","200 OK LIST_ROOMS",0,"load/list",b))return 0;if(sscanf(b,"200 OK LIST_ROOMS %d",&count)!=1||count<0){result(0,"load/list count",b);return 0;}for(int i=0;i<count;i++)if(!expect(p,"201 ROOM_DATA LIST_ROOMS",0,"load/room data",1,NULL))return 0;return 1;}
typedef struct {int n,requests,connected,logged,completed;} Worker;
static void *worker(void *arg){Worker *w=arg;Peer *p=calloc((size_t)w->n,sizeof *p);if(!p){result(0,"load/alloc",NULL);pthread_barrier_wait(&load_barrier);pthread_barrier_wait(&load_barrier);return NULL;}for(int i=0;i<w->n;i++)p[i].fd=-1;
    for(int i=0;i<w->n;i++){char u[100];if(openpeer(&p[i],"load/connect")){w->connected++;if(newuser(&p[i],u,"load/register/login"))w->logged++;else closepeer(&p[i]);}}
    pthread_barrier_wait(&load_barrier);
    for(int j=0;j<w->requests;j++)for(int i=0;i<w->n;i++)if(p[i].fd>=0){if(list_rooms(&p[i]))w->completed++;else closepeer(&p[i]);}
    pthread_barrier_wait(&load_barrier);
    for(int i=0;i<w->n;i++){if(p[i].fd>=0){R(&p[i],"EXIT","200 OK EXIT","load/exit");eofcheck(&p[i],"load/EOF");}closepeer(&p[i]);}free(p);return NULL;
}
static void load(int threads,int n,int requests,const char *label){pthread_t t[THREADS];Worker w[THREADS]={0};int started[THREADS]={0};if(pthread_barrier_init(&load_barrier,NULL,(unsigned)threads)){result(0,"barrier init",NULL);return;}for(int i=0;i<threads;i++){w[i].n=n;w[i].requests=requests;if(!pthread_create(&t[i],NULL,worker,&w[i]))started[i]=1;else {result(0,"pthread_create",NULL);exit(1);}}int conn=0,sess=0,reqs=0;for(int i=0;i<threads;i++)if(started[i]){pthread_join(t[i],NULL);conn+=w[i].connected;sess+=w[i].logged;reqs+=w[i].completed;}pthread_barrier_destroy(&load_barrier);char b[256];snprintf(b,sizeof b,"connections %d/%d; sessions %d/%d; requests %d/%d",conn,threads*n,sess,threads*n,reqs,threads*n*requests);result(conn==threads*n&&sess==threads*n&&reqs==threads*n*requests,label,b);}
typedef struct {Peer *p; char cmd[128],reply[CAP]; int ok;} Race;
static void *raceworker(void *arg){Race *r=arg;pthread_mutex_lock(&race_lock);while(!race_go)pthread_cond_wait(&race_cv,&race_lock);pthread_mutex_unlock(&race_lock);if(sendcmd(r->p,r->cmd)){long long end=nowms()+timeout_ms;while(line(r->p,r->reply,end)==1){if(r->reply[0]!='1'){r->ok=1;break;}}}return NULL;}
static void race_test(void){Peer a={.fd=-1},b={.fd=-1},c={.fd=-1};char ua[100],ub[100],uc[100],cmd[256],out[CAP],exp[256];int room,item,next;pthread_t t1,t2;
    NEED(openpeer(&a,"race/seller"));NEED(openpeer(&b,"race/buyer1"));NEED(openpeer(&c,"race/buyer2"));NEED(newuser(&a,ua,"race/login seller"));NEED(newuser(&b,ub,"race/login buyer1"));NEED(newuser(&c,uc,"race/login buyer2"));snprintf(cmd,sizeof cmd,"CREATE_ROOM %s_race",tag);NEED(req(&a,cmd,"200 OK CREATE_ROOM",0,"race/room",out));NEED(sscanf(out,"200 OK CREATE_ROOM %d",&room)==1);snprintf(cmd,sizeof cmd,"JOIN_ROOM %d",room);NEED(req(&b,cmd,"200 OK JOIN_ROOM",0,"race/join1",NULL));NEED(req(&c,cmd,"200 OK JOIN_ROOM",0,"race/join2",NULL));NEED(req(&a,"ADD_ITEM One New 100000 200000","200 OK ADD_ITEM",0,"race/item1",out));NEED(sscanf(out,"200 OK ADD_ITEM %d",&item)==1);NEED(req(&a,"ADD_ITEM Two New 100000 200000","200 OK ADD_ITEM",0,"race/item2",out));NEED(sscanf(out,"200 OK ADD_ITEM %d",&next)==1);
    Race x={.p=&b},y={.p=&c};snprintf(x.cmd,sizeof x.cmd,"BUY_NOW %d",item);strcpy(y.cmd,x.cmd);race_go=0;int s1=!pthread_create(&t1,NULL,raceworker,&x),s2=!pthread_create(&t2,NULL,raceworker,&y);pthread_mutex_lock(&race_lock);race_go=1;pthread_cond_broadcast(&race_cv);pthread_mutex_unlock(&race_lock);if(s1)pthread_join(t1,NULL);if(s2)pthread_join(t2,NULL);snprintf(exp,sizeof exp,"200 OK BUY_NOW %d 200000",item);const char *err="409 INVALID_STATE \"Active item changed\"";int ok=x.ok&&y.ok&&((!strcmp(x.reply,exp)&&!strcmp(y.reply,err))||(!strcmp(y.reply,exp)&&!strcmp(x.reply,err)));result(ok,"race/one winner, one stale",NULL);NEED(ok);NEED(req(&a,"LIST_ITEMS","200 OK LIST_ITEMS",0,"race/list",out));int count,active;ok=sscanf(out,"200 OK LIST_ITEMS %d ACTIVE=%d",&count,&active)==2&&count==2&&active==next;result(ok,"race/next item untouched (active ID)",NULL);int next_ok=0;for(int j=0;ok&&j<count;j++){NEED(expect(&a,"202 ITEM_DATA LIST_ITEMS",0,"race/item data",1,out));snprintf(exp,sizeof exp,"202 ITEM_DATA LIST_ITEMS %d ACTIVE Two New 100000 200000 100000 - - 0",next);if(!strcmp(out,exp))next_ok=1;}result(next_ok,"race/next item price and buyer unchanged",NULL);
done:closepeer(&a);closepeer(&b);closepeer(&c);
}
static void timer_test(void){
    Peer a={.fd=-1},b={.fd=-1};char ua[100],ub[100],cmd[256],exp[256],out[CAP];int room,item;
    puts("\n=== Timer (server --bid-timeout 3 --notice-gap 2) ===");
    NEED(openpeer(&a,"timer/connect seller"));NEED(openpeer(&b,"timer/connect buyer"));NEED(newuser(&a,ua,"timer/seller"));NEED(newuser(&b,ub,"timer/buyer"));
    snprintf(cmd,sizeof cmd,"CREATE_ROOM %s_timer",tag);NEED(req(&a,cmd,"200 OK CREATE_ROOM",0,"timer/room",out));NEED(sscanf(out,"200 OK CREATE_ROOM %d",&room)==1);
    snprintf(cmd,sizeof cmd,"JOIN_ROOM %d",room);NEED(req(&b,cmd,"200 OK JOIN_ROOM",0,"timer/join",NULL));
    NEED(req(&a,"ADD_ITEM Timer New 100000 250000","200 OK ADD_ITEM",0,"timer/add",out));NEED(sscanf(out,"200 OK ADD_ITEM %d",&item)==1);
    snprintf(exp,sizeof exp,"113 ITEM_EVENT %d ADD %d Timer",room,item);NEED(E(&a,exp,"timer/add event"));snprintf(exp,sizeof exp,"110 ITEM_STARTED %d %d Timer New 100000 250000",room,item);NEED(E(&a,exp,"timer/start event"));
    snprintf(cmd,sizeof cmd,"BID %d 110000",item);snprintf(exp,sizeof exp,"200 OK BID %d 110000",item);NEED(R(&b,cmd,exp,"timer/first bid"));snprintf(exp,sizeof exp,"120 NEW_BID %d %d %s 110000",room,item,ub);NEED(E(&a,exp,"timer/first bid event"));snprintf(exp,sizeof exp,"121 CLOSING_NOTICE %d %d 1/3 %s 110000",room,item,ub);NEED(E(&a,exp,"timer/first notice"));
    snprintf(cmd,sizeof cmd,"BID %d 120000",item);snprintf(exp,sizeof exp,"200 OK BID %d 120000",item);NEED(R(&b,cmd,exp,"timer/reset bid"));snprintf(exp,sizeof exp,"120 NEW_BID %d %d %s 120000",room,item,ub);NEED(E(&a,exp,"timer/reset bid event"));
    for(int j=1;j<=3;j++){snprintf(exp,sizeof exp,"121 CLOSING_NOTICE %d %d %d/3 %s 120000",room,item,j,ub);NEED(E(&a,exp,"timer/notice after reset"));}
    snprintf(exp,sizeof exp,"130 ITEM_SOLD %d %d %s 120000 BID",room,item,ub);NEED(E(&a,exp,"timer/sold to highest bidder"));snprintf(exp,sizeof exp,"131 QUEUE_EMPTY %d",room);NEED(E(&a,exp,"timer/queue empty"));
done:closepeer(&a);closepeer(&b);
}
int main(int argc,char **argv){if(argc<3||argc>4){fprintf(stderr,"Usage: %s <serverPort> <threads 1..10> [timeout_ms]\n",argv[0]);return 2;}port=atoi(argv[1]);int threads=atoi(argv[2]);if(argc==4)timeout_ms=atoi(argv[3]);if(port<1||port>65535||threads<1||threads>10||timeout_ms<500||timeout_ms>600000)return 2;signal(SIGPIPE,SIG_IGN);setvbuf(stdout,NULL,_IOLBF,0);snprintf(tag,sizeof tag,"hw6_%ld_%ld",(long)time(NULL),(long)getpid());puts("Use a dedicated test database. Test creates persistent accounts and rooms.");basic();if(getenv("HW6_TIMER_TEST"))timer_test();puts("\n=== Concurrency ===");race_test();load(2,1,5,"concurrency 1 / two independent sessions");load(1,MANY,0,"concurrency 2 / 64 connections");load(threads,PER_THREAD,REQUESTS,"concurrency 3 / threaded requests");printf("\nTOTAL checks: PASS=%d FAIL=%d\n",atomic_load(&passed),atomic_load(&failed));return atomic_load(&failed)?1:0;}
