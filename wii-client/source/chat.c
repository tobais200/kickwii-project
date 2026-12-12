/* Public Kick chat (read side). Negotiate the provider (Centrifugo since Oct 2026),
   retaining Pusher support if Kick offers it again. Posting goes through the official API (auth.c).
   keeps message/sender ids + badges, emotes shown as :name:, own echo
   merged with the real message, and live follow/sub notices polled from the developer relay. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <gccore.h>
#include <ogc/lwp.h>
#include <ogc/mutex.h>
#include <ogc/lwp_watchdog.h>
#include "tv.h"
#include "mem2.h"
#include "chat_net.h"
#include "guard.h"
#include "dlog.h"
#include "clock_sync.h"
#include "emote_text.h"
#include "chat_emote.h"
#include <strings.h>
#include <curl/curl.h>
#define NMSG 24
static tchat_t ring[NMSG] KW_MEM2_BSS("chat_ring");   /* ~41 KB: en MEM2, no en MEM1 */static int head,count,mtx_ok;
static volatile int run,gen;static mutex_t mtx;static lwp_t th=LWP_THREAD_NULL;
static unsigned long channel_id,room_id;static long last_http;static char status[96];static volatile int connected;
static void clear_messages(void){LWP_MutexLock(mtx);head=count=0;gen++;LWP_MutexUnlock(mtx);}
#define NEMO 48
static unsigned long emo_id[NEMO];static char emo_name[NEMO][32];static int emo_n;
static char me[64];static volatile int my_badges;
static void emote_seen(unsigned long id,const char*name){if(!id||!name[0]||strlen(name)>=32)return;   /* un nombre cortado no sirve para enviar */for(int i=0;i<emo_n;i++)if(emo_id[i]==id)return;int k=emo_n<NEMO?emo_n++:(int)(id%NEMO);emo_id[k]=id;snprintf(emo_name[k],32,"%s",name);}
/* "[emote:123:KEKW]" -> ":KEKW:" (la fuente de la Wii no dibuja imagenes en el chat). La conversion y el registro de donde
   quedo cada ":nombre:" para dibujar la imagen viven en emote_text.c / chat_emote.c (probados en el host). Nunca queda el
   "[emote:" ni el id numerico en el texto mostrado. */
static void emote_seen_cb(unsigned long id,const char*name){if(mtx_ok)emote_seen(id,name);}
static void emote_display_m(const char*in,tchat_t*m){emote_fill(in,m,emote_seen_cb);}
void emote_display(const char*in,char*out,int cap){emote_text_plain(in,out,cap);}
int emote_url(const char*id,char*out,int cap){if(!id||!id[0]||strlen(id)>20)return 0;for(const char*q=id;*q;q++)if(*q<'0'||*q>'9')return 0;snprintf(out,cap,"https://files.kick.com/emotes/%s/static",id);return 1;}
static void push_full(const char *name,const char *text,const char *color,const char*id,unsigned long uid,int badge,int echo,int sys) {
 char shown[TC_TEXT];LWP_MutexLock(mtx);emote_display(text,shown,sizeof(shown));
 if(!echo&&!sys&&id&&id[0])for(int k=0;k<count&&k<8;k++){tchat_t*o=&ring[(head+count-1-k)%NMSG];if(o->echo&&!strcasecmp(o->name,name)&&!strcmp(o->text,shown)){snprintf(o->id,sizeof(o->id),"%s",id);o->uid=uid;o->badge=badge;o->echo=0;gen++;LWP_MutexUnlock(mtx);return;}}
 if(count==NMSG){head=(head+1)%NMSG;count--;}
 tchat_t *m=&ring[(head+count++)%NMSG];memset(m,0,sizeof(*m));snprintf(m->name,sizeof(m->name),"%s",name);if(sys)snprintf(m->text,sizeof(m->text),"%s",shown);else emote_display_m(text,m);m->sys=sys;
 if(id)snprintf(m->id,sizeof(m->id),"%s",id);m->uid=uid;m->badge=badge;m->echo=echo;
 m->color=color[0]=='#'?strtoul(color+1,NULL,16)&0xffffff:C_ACCENT;
 if(((m->color>>16)*3+((m->color>>8)&255)*6+(m->color&255))<600)m->color=gfx_mix(m->color,0xffffff,110);
 gen++;LWP_MutexUnlock(mtx);
}
static void push(const char *name,const char *text,const char *color){push_full(name,text,color,NULL,0,0,0,0);}
void chat_notice(const char*text){if(mtx_ok)push_full("",text,"#53FC18",NULL,0,0,0,1);}
int chat_seen_emotes(unsigned long*ids,char (*names)[32],int max){if(!mtx_ok)return 0;LWP_MutexLock(mtx);int n=emo_n<max?emo_n:max;for(int i=0;i<n;i++){ids[i]=emo_id[i];snprintf(names[i],32,"%s",emo_name[i]);}LWP_MutexUnlock(mtx);return n;}
int chat_my_badges(void){return my_badges;}
static int badge_bits(const char*identity){int b=0;const char*arr=identity?jget(identity,"badges"):NULL;for(const char*e=arr?jarr_first(arr):NULL;e;e=jarr_next(e)){char t[32];const char*v=jget(e,"type");t[0]=0;if(v&&!jis_null(v))jstr(v,t,sizeof(t));if(!strcmp(t,"moderator"))b|=CB_MOD;else if(!strcmp(t,"broadcaster"))b|=CB_OWNER;else if(!strcmp(t,"subscriber")||!strcmp(t,"founder"))b|=CB_SUB;else if(!strcmp(t,"vip"))b|=CB_VIP;}return b;}
typedef struct {char *data;size_t len,cap;} response;
static size_t write_response(char *p,size_t s,size_t n,void *u) {
 response *r=u;size_t k=s*n;if(k>r->cap-r->len)return 0;memcpy(r->data+r->len,p,k);r->len+=k;r->data[r->len]=0;return k;
}
static int public_post(const char *url,const char *body,char *out,int size) {
 CURL *c=curl_easy_init();if(!c)return 0;char err[CURL_ERROR_SIZE];err[0]=0;response r={out,0,(size_t)size-1};out[0]=0;
 sh_curl_common(c,err);curl_easy_setopt(c,CURLOPT_URL,url);curl_easy_setopt(c,CURLOPT_POSTFIELDS,body);
 curl_easy_setopt(c,CURLOPT_WRITEFUNCTION,write_response);curl_easy_setopt(c,CURLOPT_WRITEDATA,&r);
 curl_easy_setopt(c,CURLOPT_CONNECTTIMEOUT,5L);curl_easy_setopt(c,CURLOPT_TIMEOUT,8L);curl_easy_setopt(c,CURLOPT_NOSIGNAL,1L);
 chat_net progress={.running=&run};curl_easy_setopt(c,CURLOPT_NOPROGRESS,0L);curl_easy_setopt(c,CURLOPT_XFERINFOFUNCTION,cn_progress);curl_easy_setopt(c,CURLOPT_XFERINFODATA,&progress);
 struct curl_slist *h=NULL;h=curl_slist_append(h,"Content-Type: application/json");h=curl_slist_append(h,"Origin: https://kick.com");h=curl_slist_append(h,"Accept: application/json");curl_easy_setopt(c,CURLOPT_HTTPHEADER,h);
 CURLcode rc=curl_easy_perform(c);long code=0;curl_easy_getinfo(c,CURLINFO_RESPONSE_CODE,&code);curl_slist_free_all(h);curl_easy_cleanup(c);last_http=code;
 if(rc==CURLE_ABORTED_BY_CALLBACK||!run)return 0;   /* chat_stop() corto el pedido a proposito: no es un error, ni estado ni log */
 if(rc!=CURLE_OK||code!=200){snprintf(status,sizeof(status),"Chat Kick: HTTP %ld / curl %d",code,rc);dlog("chat: pedido de conexion fallo (HTTP %ld, curl %d: %.60s)",code,(int)rc,err);return 0;}return 1;
}
static void copy_field(const char *o,const char *key,char *out,int size){const char *v=o?jget(o,key):NULL;out[0]=0;if(v&&!jis_null(v))jstr(v,out,size);}
/* Quita del chat local un mensaje (id) o todos los de un usuario (who); lo disparan eventos del servidor (mensaje borrado o ban). */
void chat_forget(const char*mid,const char*who){if(!mtx_ok)return;if(!mid)mid="";if(!who)who="";if(!mid[0]&&!who[0])return;LWP_MutexLock(mtx);int w=0;for(int k=0;k<count;k++){tchat_t m=ring[(head+k)%NMSG];if((mid[0]&&!strcmp(m.id,mid))||(who[0]&&!m.sys&&!strcasecmp(m.name,who)))continue;ring[(head+w)%NMSG]=m;w++;}count=w;gen++;LWP_MutexUnlock(mtx);}
/* ---- encuesta activa (v1.2). Kick la manda por el mismo canal del chat (PollUpdateEvent /
   PollDeleteEvent) y la publica en /api/v2/channels/<slug>/polls. Solo lectura: votar requiere
   la sesion web de kick.com y la API oficial (OAuth) no tiene un endpoint de voto. */
static kpoll_t kp;static u64 kp_t;static volatile int kp_gen;static char cslug[48];static volatile int poll_cancel;
static volatile int ui_hidden,poll_resync;   /* v1.3: columna del chat oculta (ver chat_set_visible) */
static void poll_clear(void){if(!mtx_ok)return;LWP_MutexLock(mtx);if(kp.active){kp.active=0;kp_gen++;}LWP_MutexUnlock(mtx);}
static void poll_parse(const char *po){
 if(!po||jis_null(po)||*jws(po)!='{'){poll_clear();return;}
 kpoll_t t;memset(&t,0,sizeof(t));copy_field(po,"title",t.title,sizeof(t.title));
 const char *arr=jget(po,"options"),*e;
 for(e=arr?jarr_first(arr):NULL;e&&t.n<POLL_MAXC;e=jarr_next(e)){copy_field(e,"label",t.choice[t.n],sizeof(t.choice[0]));const char*v=jget(e,"votes");t.votes[t.n]=v&&!jis_null(v)?(int)jnum(v):0;if(t.votes[t.n]<0)t.votes[t.n]=0;t.total+=t.votes[t.n];t.n++;}
 const char *rm=jget(po,"remaining");long rem=rm&&!jis_null(rm)?(long)jnum(rm):0;
 t.remain_ms=rem*1000;t.active=t.n>0&&rem>0;
 LWP_MutexLock(mtx);kp=t;kp_t=gettime();kp_gen++;LWP_MutexUnlock(mtx);
}
int poll_gen(void){return kp_gen;}
int poll_get(kpoll_t *out){
#ifdef POLL_DEMO
    {   /* SOLO para capturas de prueba (nunca en una version publicada): encuesta de ejemplo */
        static u64 dt0; static const char *const ch[5] = { "Elden Ring", "Minecraft", "GTA VI", "Charlar con el chat", "Fortnite" };
        static const int vv[5] = { 412, 268, 655, 97, 140 };
        int i; if (!dt0) dt0 = gettime();
        memset(out, 0, sizeof(*out));
        snprintf(out->title, sizeof(out->title), "%s", "\xc2\xbfQu\xc3\xa9 jugamos despu\xc3\xa9s? (demo)");
        out->n = 5; for (i = 0; i < 5; i++) { snprintf(out->choice[i], sizeof(out->choice[0]), "%s", ch[i]); out->votes[i] = vv[i]; out->total += vv[i]; }
        long el = (long)ticks_to_millisecs(gettime() - dt0) % 120000;
        out->remain_ms = 125000 - el; out->active = 1;
        return 1;
    }
#endif
 if(!mtx_ok){memset(out,0,sizeof(*out));return 0;}
 LWP_MutexLock(mtx);*out=kp;u64 t=kp_t;LWP_MutexUnlock(mtx);
 if(out->active){out->remain_ms-=(long)ticks_to_millisecs(gettime()-t);if(out->remain_ms<=0){out->remain_ms=0;out->active=0;}}
 return out->active;
}
static void poll_fetch_rest(void){
 char url[160];sh_resp_t r;memset(&r,0,sizeof(r));
 if(!cslug[0])return;
 snprintf(url,sizeof(url),"https://kick.com/api/v2/channels/%s/polls",cslug);
 sh_request_bg(url,NULL,&r,&poll_cancel);
 if(r.res==0&&r.code==200&&r.data&&*jws(r.data)=='{'){const char*d=jget(jws(r.data),"data");const char*po=d&&!jis_null(d)?jget(d,"poll"):NULL;if(!po&&d&&!jis_null(d)&&jget(d,"title"))po=d;if(po)poll_parse(po);}
 /* 404 {"message":"Poll not found"} = no hay encuesta */
 sh_resp_free(&r);
}
static int process_event(chat_net *n,char *json,int provider,int *subscribed) {
 const char *err=jget(json,"error");if(err&&!jis_null(err)){snprintf(status,sizeof(status),T("Kick rechazó chat público; reintento con espera"));connected=0;return -2;}
 if(!strcmp(jws(json),"{}")){cn_send(n,"{}");return 1;}
 char event[128];const char *env=json;
 if(provider==1) {
  const char *connect=jget(json,"connect");
  if(connect){char sub[160];snprintf(sub,sizeof(sub),"{\"id\":2,\"subscribe\":{\"channel\":\"chatrooms.%lu.v2\"}}",room_id);return cn_send(n,sub);}
  if(jget(json,"subscribe")){*subscribed=1;connected=1;snprintf(status,sizeof(status),T("Kick WSS: conectado (solo lectura)"));}
  env=jpath(json,"push.pub.data");if(!env)return 1;
 }
 copy_field(env,"event",event,sizeof(event));
 if(!strcmp(event,"pusher:error")){snprintf(status,sizeof(status),T("Kick retiró este servidor Pusher"));connected=0;return -2;}
 if(!strcmp(event,"pusher:ping"))return cn_send(n,"{\"event\":\"pusher:pong\",\"data\":{}}");
 if(!strcmp(event,"pusher:connection_established")){char sub[200];snprintf(sub,sizeof(sub),"{\"event\":\"pusher:subscribe\",\"data\":{\"auth\":\"\",\"channel\":\"chatrooms.%lu.v2\"}}",room_id);return cn_send(n,sub);}
 if(!strcmp(event,"pusher_internal:subscription_succeeded")){*subscribed=1;connected=1;snprintf(status,sizeof(status),T("Kick Pusher: conectado"));}
 if(strstr(event,"ChatroomClearEvent")){clear_messages();return 1;}
 if(strstr(event,"MessageDeletedEvent")||strstr(event,"UserBannedEvent")){
  const char *dd=jget(env,"data");char dec[4096];if(dd&&*jws(dd)=='"'){jstr(dd,dec,sizeof(dec));dd=dec;}
  char mid[48]="",who[48]="";if(dd){copy_field(jget(dd,"message"),"id",mid,sizeof(mid));copy_field(jget(dd,"user"),"username",who,sizeof(who));}
  if(!mid[0]&&!who[0]){clear_messages();return 1;}
  chat_forget(mid,who);return 1;
 }
 if(strstr(event,"PollDeleteEvent")){poll_clear();return 1;}
 if(strstr(event,"PollUpdateEvent")&&ui_hidden){poll_resync=1;return 1;}   /* v1.3: oculto: se resincroniza al mostrar */
 if(strstr(event,"PollUpdateEvent")){const char *pd=jget(env,"data");static char pdec[8192];if(pd&&*jws(pd)=='"'){jstr(pd,pdec,sizeof(pdec));pd=pdec;}if(pd)poll_parse(jget(pd,"poll"));return 1;}
 if(!strstr(event,"ChatMessageEvent"))return 1;
 const char *data=jget(env,"data");if(!data)return 1;
 char decoded[16384];if(*jws(data)=='"'){jstr(data,decoded,sizeof(decoded));data=decoded;}
 char name[48],text[512],color[16],id[48];copy_field(jget(data,"sender"),"username",name,sizeof(name));copy_field(data,"content",text,sizeof(text));copy_field(jpath(data,"sender.identity"),"color",color,sizeof(color));copy_field(data,"id",id,sizeof(id));
 const char*sid=jpath(data,"sender.id");unsigned long uid=sid&&!jis_null(sid)?(unsigned long)jnum(sid):0;int badge=badge_bits(jpath(data,"sender.identity"));
 for(char*q=id;*q;q++)if(!((*q>='0'&&*q<='9')||(*q>='a'&&*q<='f')||(*q>='A'&&*q<='F')||*q=='-')){id[0]=0;break;}
 if(me[0]&&!strcasecmp(name,me))my_badges=badge;
 if(name[0]&&text[0])push_full(name,text,color,id,uid,badge,0,0);
 return 1;
}
static int provider_url(const char *url,int provider) {
 if(strncmp(url,"wss://",6))return 0;
 const char *host=url+6,*slash=strchr(host,'/');if(!slash)return 0;
 const char *suffix=provider==1?".platform.kick.com":".pusher.com";
 size_t n=strlen(suffix),len=slash-host;if(len<=n||memcmp(slash-n,suffix,n))return 0;
 const char *c;for(c=host;c<slash;c++)if(!((*c>='a'&&*c<='z')||(*c>='0'&&*c<='9')||*c=='.'||*c=='-'))return 0;
 return provider==1?!strncmp(host,"realtime.",9)&&!strcmp(slash,"/connection/websocket"):!strncmp(host,"ws-",3)&&!strncmp(slash,"/app/",5);
}
#ifdef GUARD_TEST_CHAT
#include <sys/socket.h>
#include <netinet/in.h>
static volatile int test_stuck;
void chat_test_stuck(void){test_stuck=1;}
#endif
static void *chat_thread_body(void *unused) {
 (void)unused;chat_net *net=calloc(1,sizeof(*net));char *response=malloc(16384);if(!net||!response){free(net);free(response);return NULL;}
 int failures=0;
 poll_fetch_rest();
 while(run) {
  char uuid[64],url[768],body[512],token[4096];unsigned long t=(unsigned long)gettime();
  snprintf(uuid,sizeof(uuid),"%08lx-%04x-4%03x-%04x-%08x%04x",t,rand()&65535,rand()&4095,0x8000|(rand()&16383),rand(),rand()&65535);
  snprintf(url,sizeof(url),"https://web.kick.com/api/v1/realtime/channels/%lu/chat/connection",channel_id);
  snprintf(body,sizeof(body),"{\"client\":{\"id\":\"%s\",\"type\":\"web\"},\"capabilities\":{\"accepted_providers\":[{\"provider\":\"centrifugo\"},{\"provider\":\"pusher\"}]}}",uuid);
  snprintf(status,sizeof(status),T("Conectando chat público Kick..."));connected=0;int ok=public_post(url,body,response,16384),provider=0,terminal=0,subscribed=0;
  if(ok){const char *arr=jpath(response,"data.connections"),*c;
   for(c=arr?jarr_first(arr):NULL;c;c=jarr_next(c)) {
    char p[32];copy_field(c,"provider",p,sizeof(p));
    if(!strcmp(p,"centrifugo")){provider=1;copy_field(jget(c,"credentials"),"url",url,sizeof(url));break;}
    if(!strcmp(p,"pusher")){char key[80],cluster[24];copy_field(jget(c,"credentials"),"app_key",key,sizeof(key));copy_field(jget(c,"credentials"),"cluster",cluster,sizeof(cluster));snprintf(url,sizeof(url),"wss://ws-%s.pusher.com/app/%s?protocol=7&client=js&version=8.4.0&flash=false",cluster,key);provider=2;break;}
   }
  }
  if(!ok&&(last_http==401||last_http==403||last_http==429))terminal=1;
  if(ok&&provider==1){snprintf(body,sizeof(body),"{\"client_id\":\"%s\"}",uuid);ok=public_post("https://web.kick.com/api/v1/realtime/auth/connection",body,response,16384);copy_field(jget(response,"data"),"token",token,sizeof(token));ok=ok&&token[0];if(!ok&&(last_http==401||last_http==403||last_http==429))terminal=1;}
  /* Only the public provider hosts are eligible; never follow arbitrary API targets. */
  int allowed=provider&&provider_url(url,provider);
  if(ok&&allowed&&cn_open(net,url,1,"https://kick.com",&run)) {
   if(provider==1){char intro[4608];snprintf(intro,sizeof(intro),"{\"id\":1,\"connect\":{\"token\":\"%s\",\"name\":\"js\"}}",token);ok=cn_send(net,intro);memset(token,0,sizeof(token));}
   u64 started=gettime(),last=started;unsigned batch=0;
   while(run&&ok) {
#ifdef GUARD_TEST_CHAT
    if(test_stuck){test_stuck=0;int fd=socket(AF_INET,SOCK_STREAM,0);struct sockaddr_in a;memset(&a,0,sizeof a);a.sin_family=AF_INET;a.sin_port=8977;a.sin_addr.s_addr=0x7f000001;
     guard_sock_add(fd);int cr=connect(fd,(struct sockaddr*)&a,sizeof a);dlog("PRUEBA: chat conectado a un servidor mudo (%d), recv bloqueante...",cr);char b[8];int g=recv(fd,b,sizeof b,0);dlog("PRUEBA: recv volvio %d",g);guard_sock_del(fd);close(fd);}
#endif
    int rc=cn_message(net);if(rc<0)break;
    if(rc>0){last=gettime();char *save,*line=strtok_r(net->msg,"\n",&save);while(line){int result=process_event(net,line,provider,&subscribed);if(result<=0){ok=0;terminal=result==-2;break;}line=strtok_r(NULL,"\n",&save);}}
    else usleep(20000);
    if(poll_resync&&!ui_hidden){poll_resync=0;poll_fetch_rest();}   /* v1.3: chat visible otra vez */
    if(++batch%8==0)usleep(5000);
    u64 now=gettime();if(ticks_to_millisecs(now-last)>90000)break;
    if(!subscribed&&ticks_to_millisecs(now-started)>15000)break;
    if(ticks_to_millisecs(now-started)>35*60*1000)break; /* renew anonymous guest session before expiry */
   }
   cn_close(net);
  }
  else if(ok&&allowed)dlog("chat: no se pudo abrir el websocket");
  if(!run)break;
  if(subscribed)failures=0;else if(failures<5)failures++;
  int wait=terminal?300:(1<<failures);snprintf(status,sizeof(status),T("Chat desconectado; reintento en %d s"),wait);connected=0;
  int i;for(i=0;i<wait*10&&run;i++)usleep(100000);
 }
 cn_close(net);free(net);free(response);return NULL;
}
/* ---- avisos en vivo (seguidores/suscripciones) desde el relay del desarrollador ---- */
static lwp_t nth=LWP_THREAD_NULL;static volatile int nrun;static unsigned long nb;static char nrelay[400];
static int relay_rc;
static long relay_call(const char*url,const char*post,char*out,int size){
 CURL*c=curl_easy_init();if(!c)return 0;char err[CURL_ERROR_SIZE];response r={out,0,(size_t)size-1};out[0]=0;sh_curl_common(c,err);
 curl_easy_setopt(c,CURLOPT_URL,url);curl_easy_setopt(c,CURLOPT_FOLLOWLOCATION,0L);
#ifdef AUTH_MOCK
 curl_easy_setopt(c,CURLOPT_PROTOCOLS_STR,"HTTP,HTTPS");
#else
 curl_easy_setopt(c,CURLOPT_PROTOCOLS_STR,"HTTPS");
#endif
 if(post)curl_easy_setopt(c,CURLOPT_POSTFIELDS,post);curl_easy_setopt(c,CURLOPT_WRITEFUNCTION,write_response);curl_easy_setopt(c,CURLOPT_WRITEDATA,&r);
 curl_easy_setopt(c,CURLOPT_CONNECTTIMEOUT,20L);curl_easy_setopt(c,CURLOPT_TIMEOUT,40L);curl_easy_setopt(c,CURLOPT_NOSIGNAL,1L);
 /* chat_net lleva un buffer de 32 KB: no va en la pila del hilo de avisos (rompía el TLS en la Wii real). */
 static chat_net progress;progress.running=&nrun;curl_easy_setopt(c,CURLOPT_NOPROGRESS,0L);curl_easy_setopt(c,CURLOPT_XFERINFOFUNCTION,cn_progress);curl_easy_setopt(c,CURLOPT_XFERINFODATA,&progress);
 struct curl_slist*h=curl_slist_append(NULL,"Accept: application/json");curl_easy_setopt(c,CURLOPT_HTTPHEADER,h);
 CURLcode rc=curl_easy_perform(c);long code=0;curl_easy_getinfo(c,CURLINFO_RESPONSE_CODE,&code);curl_slist_free_all(h);curl_easy_cleanup(c);relay_rc=(int)rc;return rc==CURLE_OK?code:0;
}
static void nsleep(int sec){for(int i=0;i<sec*10&&nrun;i++)usleep(100000);}
/* v1.3: columna del chat oculta (video a pantalla completa): los avisos dejan de consultar el relay
   y las encuestas no se procesan; al volver a mostrarla se reanudan y la encuesta se resincroniza. */
void chat_set_visible(int v){int h=!v;if(h==ui_hidden)return;ui_hidden=h;if(!h)poll_resync=1;dlog("chat: columna %s (avisos/encuestas %s)",h?"oculta":"visible",h?"en pausa":"activos");}
static void notice_line(const char*ev){
 char kind[16],user[40],line[200];copy_field(ev,"kind",kind,sizeof(kind));copy_field(ev,"user",user,sizeof(user));if(!user[0])return;
 for(char*q=user;*q;q++)if((unsigned char)*q<32)*q=' ';
 long n=(long)jnum(jget(ev,"count")),months=(long)jnum(jget(ev,"months"));
 if(!strcmp(kind,"follow"))snprintf(line,sizeof(line),T("\xc2\xbb %s empez\xc3\xb3 a seguir el canal"),user);
 else if(!strcmp(kind,"sub"))snprintf(line,sizeof(line),T("\xc2\xbb %s se suscribi\xc3\xb3"),user);
 else if(!strcmp(kind,"resub")){if(months>1)snprintf(line,sizeof(line),T("\xc2\xbb %s renov\xc3\xb3 su suscripci\xc3\xb3n (%ld meses)"),user,months);else snprintf(line,sizeof(line),T("\xc2\xbb %s renov\xc3\xb3 su suscripci\xc3\xb3n"),user);}
 else if(!strcmp(kind,"gift")){if(n<=1)snprintf(line,sizeof(line),T("\xc2\xbb %s regal\xc3\xb3 una suscripci\xc3\xb3n"),user);else snprintf(line,sizeof(line),T("\xc2\xbb %s regal\xc3\xb3 %ld suscripciones"),user,n);}
 else return;
 push_full("",line,"#53FC18",NULL,0,0,0,1);
}
static void *notice_thread_body(void*unused){
 (void)unused;char *buf=malloc(8192);if(!buf)return NULL;long seq=-1;u64 watched=0;int said=0;
 while(nrun){
  if(ui_hidden){usleep(250000);continue;}   /* v1.3: pausa con el chat oculto */
  char url[512],body[64];u64 now=gettime();
  if(!watched||ticks_to_millisecs(now-watched)>25*60*1000){
   snprintf(url,sizeof(url),"%s/events/watch",nrelay);snprintf(body,sizeof(body),"broadcaster_user_id=%lu",nb);long c=relay_call(url,body,buf,8192);
   if(!nrun)break;
   if(c==200){watched=gettime();if(seq<0)seq=(long)jnum(jget(buf,"seq"));if(!said){said=1;push_full("",T("\xc2\xbb Avisos de seguidores y suscripciones activados"),"#7f8a8f",NULL,0,0,0,1);}}
   else{if(!said){said=1;char t[160];snprintf(t,sizeof(t),c==503?T("Avisos de seguidores/suscripciones no disponibles por ahora (lo activa el desarrollador)."):c?T("Avisos de seguidores/suscripciones: el relay respondió HTTP %ld; reintento en un minuto."):T("Avisos de seguidores/suscripciones: sin conexión con el relay (red %ld); reintento en un minuto."),c?c:(long)relay_rc);push_full("",t,"#7f8a8f",NULL,0,0,0,1);}nsleep(c==503?600:60);continue;}
  }
  snprintf(url,sizeof(url),"%s/events/poll?b=%lu&after=%ld",nrelay,nb,seq<0?0:seq);long c=relay_call(url,NULL,buf,8192);
  if(c==200){long ns=(long)jnum(jget(buf,"seq"));const char*arr=jget(buf,"events");if(seq>=0)for(const char*e=arr?jarr_first(arr):NULL;e;e=jarr_next(e))notice_line(e);seq=ns;const char*act=jget(buf,"active");if(act&&!strncmp(jws(act),"false",5))watched=0;}
  else if(c==503)watched=0;
  nsleep(c==200?15:45);
 }
 free(buf);return NULL;
}
/* el hilo principal NUNCA espera sin limite a un hilo de chat/avisos.
 * Antes chat_stop() hacia LWP_JoinThread directo: si el hilo estaba trabado en un socket de IOS
 * (Wi-Fi que se corta, en la Wii real curl no siempre logra aplicar sus timeouts) la imagen quedaba
 * congelada con el audio sonando y sin botones. Ahora: se le avisa, a los 1,5 s se le cortan los
 * sockets y a los 4 s se lo abandona (queda "zombi" y se une cuando termina; mientras tanto no se
 * arranca otro, porque comparten la bandera run). */
static volatile int th_done=1,nth_done=1;static lwp_t th_zombie=LWP_THREAD_NULL,nth_zombie=LWP_THREAD_NULL;
static int pending_start;static kstream_t pending_s;
static void *chat_thread(void *a){chat_thread_body(a);th_done=1;return NULL;}
static void *notice_thread(void *a){notice_thread_body(a);nth_done=1;return NULL;}
static int stop_bounded(lwp_t *t,volatile int *runflag,volatile int *done,lwp_t *zombie,const char *name){
 if(*t==LWP_THREAD_NULL)return 1;
 *runflag=0;u64 t0=gettime();int killed=0;guard_where(name);
 while(!*done){u32 ms=ticks_to_millisecs(gettime()-t0);
  if(ms>1500&&!killed){killed=1;int n=guard_kill_socks(*t);dlog("chat: %s no termina en 1,5 s; corto %d socket(s)",name,n);}
  if(ms>4000){dlog("chat: %s sigue trabado; no se lo espera (zombi)",name);*zombie=*t;*t=LWP_THREAD_NULL;return 0;}
  guard_beat();usleep(10000);}
 LWP_JoinThread(*t,NULL);*t=LWP_THREAD_NULL;return 1;}
static int reap(lwp_t *zombie,volatile int *done){if(*zombie==LWP_THREAD_NULL)return 1;if(!*done)return 0;LWP_JoinThread(*zombie,NULL);*zombie=LWP_THREAD_NULL;dlog("chat: el hilo abandonado termino");return 1;}
static void rp_halt(void);
static void notices_stop(void){stop_bounded(&nth,&nrun,&nth_done,&nth_zombie,"chat_stop/avisos");}
static void notices_start(unsigned long b){notices_stop();if(!reap(&nth_zombie,&nth_done))return;const char*r=auth_relay();if(!b||!r||!r[0]||strlen(r)>=sizeof(nrelay))return;snprintf(nrelay,sizeof(nrelay),"%s",r);nb=b;nrun=1;nth_done=0;if(LWP_CreateThread(&nth,notice_thread,NULL,NULL,160*1024,40)<0){nrun=0;nth_done=1;nth=LWP_THREAD_NULL;}}
void chat_stop(void){pending_start=0;poll_cancel=1;connected=0;rp_halt();notices_stop();stop_bounded(&th,&run,&th_done,&th_zombie,"chat_stop/chat");guard_where("loop");}
/* hilo principal, cada cuadro (chat_get): arranca el chat que quedo esperando a un zombi */
static void chat_retry_pending(void);
static void rp_launch(void);
static int rp_mode;
void chat_start(const kstream_t *s){chat_stop();
 if(rp_mode){rp_launch();return;}
 if(!reap(&th_zombie,&th_done)){pending_s=*s;pending_start=1;snprintf(status,sizeof(status),T("Chat: cerrando la conexión anterior..."));connected=0;return;}if(!mtx_ok){LWP_MutexInit(&mtx,false);mtx_ok=1;}clear_messages();poll_clear();poll_cancel=0;snprintf(cslug,sizeof(cslug),"%s",s->slug);my_badges=0;LWP_MutexLock(mtx);emo_n=0;LWP_MutexUnlock(mtx);snprintf(me,sizeof(me),"%s",auth_login());notices_start(s->broadcaster_user_id);channel_id=s->channel_id;room_id=s->chatroom_id;if(!channel_id||!room_id){snprintf(status,sizeof(status),T("Chatroom no disponible"));connected=0;return;}run=1;th_done=0;if(LWP_CreateThread(&th,chat_thread,NULL,NULL,192*1024,48)<0){run=0;th_done=1;th=LWP_THREAD_NULL;}}
static void chat_retry_pending(void){if(pending_start&&th_done&&th==LWP_THREAD_NULL){kstream_t s=pending_s;pending_start=0;chat_start(&s);}}

/* ---------------------------------------------------------------- v1.6: chat de un VOD (repeticion)
 * Kick no tiene un endpoint de "chat del VOD": el reproductor web pide los mensajes del canal alrededor de la hora
 * real de cada momento del VOD (api/v2/channels/<id>/messages?cursor=<microsegundos UTC>; devuelve hasta 25 mensajes
 * ANTERIORES a ese instante, del mas nuevo al mas viejo, con color, insignias y emotes como el chat en vivo).
 * Hora real = inicio de la emision (start_time) + posicion del VOD. Un hilo baja ventanas de 10 s por delante de
 * la reproduccion (hasta 3 paginas por ventana), las guarda en un buffer chico (RP_MAX) y las muestra en el mismo
 * anillo del chat en vivo cuando la posicion las alcanza. Al buscar (seek) hacia atras o lejos se vacia todo y se
 * carga el contexto de los ultimos 20 s. En pausa no avanza. En chats muy rapidos se muestra una muestra de cada
 * ventana (3 paginas = 75 mensajes por 10 s). Sin mensajes en el rango del VOD: aviso corto. */
#define RP_MAX 160
#define RP_WIN 10      /* segundos por ventana */
#define RP_AHEAD 14    /* cuanto por delante de la reproduccion se baja */
typedef struct { long long t; char name[28], text[TC_TEXT], color[16], id[48]; unsigned long uid; int badge; } rpmsg_t;
static rpmsg_t rp_buf[RP_MAX] KW_MEM2_BSS("chat_rp");   /* ~100 KB: en MEM2 */ static int rp_n;
static volatile int rp_run, rp_done = 1, rp_cancel; static lwp_t rp_th = LWP_THREAD_NULL, rp_zom = LWP_THREAD_NULL;
static unsigned long rp_cid; static long long rp_t0; static int rp_dur;
static long long rp_epoch(const char *t) { int Y, M, D, h = 0, m = 0, sc = 0; if (!t || sscanf(t, "%d-%d-%d%*c%d:%d:%d", &Y, &M, &D, &h, &m, &sc) < 3) return 0; return sh_clock_epoch(Y, M, D, h, m, sc); }
/* pide una pagina anterior a `cursor_us`; agrega al buffer los mensajes de [lo, hi). Devuelve el cursor siguiente
 * (microsegundos, 0 si no hay mas), -1 si fallo. *minT = el mensaje mas viejo de la pagina, *any = cantidad de mensajes de la pagina */
/* un solo handle de curl para todo el hilo (keep-alive: un apretón de manos TLS en toda la repeticion, no uno por pagina) */
#define RP_MAXRESP (96 * 1024)
static CURL *rp_c; static char *rp_data; static size_t rp_len, rp_cap;
static size_t rp_wr(char *p, size_t sz, size_t n, void *u) {
    (void)u; size_t k = sz * n;
    if (rp_len + k + 1 > RP_MAXRESP) return 0;
    if (rp_len + k + 1 > rp_cap) { size_t nc = rp_cap ? rp_cap * 2 : 32 * 1024; while (nc < rp_len + k + 1) nc *= 2; char *nb = realloc(rp_data, nc); if (!nb) return 0; rp_data = nb; rp_cap = nc; }
    memcpy(rp_data + rp_len, p, k); rp_len += k; rp_data[rp_len] = 0; return k;
}
static int rp_prog(void *u, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d) { (void)u; (void)a; (void)b; (void)c; (void)d; return rp_cancel; }
static long rp_get(const char *url) {   /* codigo HTTP (200 = ok) o -1; la respuesta queda en rp_data */
    char eb[CURL_ERROR_SIZE]; long code = 0; eb[0] = 0;
    rp_len = 0; if (rp_data) rp_data[0] = 0;
    if (!sh_net_ready()) return -1;
    if (!rp_c && !(rp_c = curl_easy_init())) return -1;
    sh_curl_common(rp_c, eb);
    curl_easy_setopt(rp_c, CURLOPT_URL, url); curl_easy_setopt(rp_c, CURLOPT_HTTPGET, 1L); curl_easy_setopt(rp_c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(rp_c, CURLOPT_NOPROGRESS, 0L); curl_easy_setopt(rp_c, CURLOPT_XFERINFOFUNCTION, rp_prog); curl_easy_setopt(rp_c, CURLOPT_XFERINFODATA, NULL);
    curl_easy_setopt(rp_c, CURLOPT_WRITEFUNCTION, rp_wr); curl_easy_setopt(rp_c, CURLOPT_WRITEDATA, NULL);
    curl_easy_setopt(rp_c, CURLOPT_TIMEOUT, 15L); curl_easy_setopt(rp_c, CURLOPT_CONNECTTIMEOUT, 8L); curl_easy_setopt(rp_c, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(rp_c, CURLOPT_RANGE, NULL);
    int res = curl_easy_perform(rp_c);
    curl_easy_getinfo(rp_c, CURLINFO_RESPONSE_CODE, &code);
    if (res != CURLE_OK) { curl_easy_cleanup(rp_c); rp_c = NULL; return -1; }
    return code;
}
static void rp_net_close(void) { if (rp_c) { curl_easy_cleanup(rp_c); rp_c = NULL; } free(rp_data); rp_data = NULL; rp_len = rp_cap = 0; }
static long long rp_page(long long cursor_us, long long lo, long long hi, long long *minT, long long *maxT, int *any) {
    char url[160];
    snprintf(url, sizeof url, "https://kick.com/api/v2/channels/%lu/messages?cursor=%lld", rp_cid, cursor_us);
    long hc = rp_get(url);
    sh_resp_t r; memset(&r, 0, sizeof r); r.res = hc < 0 ? 1 : 0; r.code = hc; r.data = rp_data;
    long long next = -1; *any = 0; *minT = 0; *maxT = 0;
    if (r.res == 0 && r.code == 200 && r.data && *jws(r.data) == '{') {
        const char *d = jget(jws(r.data), "data"), *arr = d ? jget(d, "messages") : NULL, *e; const char *cu = d ? jget(d, "cursor") : NULL;
        next = 0;
        if (cu && !jis_null(cu)) { char cb[40]; if (*jws(cu) == '"') { jstr(cu, cb, sizeof cb); next = strtoll(cb, NULL, 10); } else next = jnum(cu); }
        for (e = arr ? jarr_first(arr) : NULL; e; e = jarr_next(e)) {
            char ts[40], type[16]; copy_field(e, "created_at", ts, sizeof ts);
            long long t = rp_epoch(ts); if (!t) continue;
            (*any)++; if (!*minT || t < *minT) *minT = t; if (t > *maxT) *maxT = t;
            copy_field(e, "type", type, sizeof type);
            if (type[0] && strcmp(type, "message") && strcmp(type, "reply")) continue;
            if (t < lo || t >= hi || rp_n >= RP_MAX) continue;
            rpmsg_t m; memset(&m, 0, sizeof m); m.t = t;
            copy_field(jget(e, "sender"), "username", m.name, sizeof m.name); copy_field(e, "content", m.text, sizeof m.text);
            copy_field(jpath(e, "sender.identity"), "color", m.color, sizeof m.color); copy_field(e, "id", m.id, sizeof m.id);
            const char *sid = jpath(e, "sender.id"); m.uid = sid && !jis_null(sid) ? (unsigned long)jnum(sid) : 0; m.badge = badge_bits(jpath(e, "sender.identity"));
            if (!m.name[0] || !m.text[0]) continue;
            int dup = 0; for (int k = 0; k < rp_n; k++) if (!strcmp(rp_buf[k].id, m.id) && m.id[0]) { dup = 1; break; }
            if (dup) continue;
            int k = rp_n++; while (k > 0 && rp_buf[k - 1].t > m.t) { rp_buf[k] = rp_buf[k - 1]; k--; } rp_buf[k] = m;   /* ordenado por hora */
        }
    }
    return next;
}
static int rp_window(long long lo, long long hi) {   /* 1 = ventana pedida (aunque este vacia), 0 = fallo de red */
    long long cur = hi * 1000000LL, minT, maxT; int any, pages = 0, ok = 0;
    while (rp_run && pages < 3) {
        long long nx = rp_page(cur, lo, hi, &minT, &maxT, &any); pages++;
        if (nx < 0) break;
        ok = 1;
        if (!any || !nx || minT < lo || nx >= cur) break;
        cur = nx;
    }
    return ok;
}
static void rp_sleep(int ms) { for (int k = 0; k < ms / 20 && rp_run; k++) usleep(20000); }
static void *rp_body(void *u) {
    (void)u;
    long long T, last = -1, fetched_hi = 0; int fails = 0, nodata_checked = 0;
    while (rp_run) {
        T = rp_t0 + (long long)tp_position();
        if (!nodata_checked) {   /* hay chat guardado de esta emision? mira la pagina mas nueva del rango del VOD */
            long long minT, maxT; int any; long long end = rp_t0 + (rp_dur > 0 ? rp_dur : 3600) + 30;
            long long nx = rp_page(end * 1000000LL, 1LL << 62, 1LL << 62, &minT, &maxT, &any);   /* solo mide: no guarda nada */
            if (nx >= 0) {
                nodata_checked = 1;
                if (!any || maxT < rp_t0 - 60) {   /* ningun mensaje, o el ultimo es de antes de la emision */
                    dlog("chat VOD: sin mensajes en el rango (%d en la pagina, el mas nuevo %lld, inicio %lld)", any, maxT, rp_t0);
                    snprintf(status, sizeof status, "%s", T("Este VOD no tiene chat guardado."));
                    connected = 0;
                    break;
                }
            } else if (++fails >= 3) { snprintf(status, sizeof status, "%s", T("No se pudo cargar el chat del VOD.")); connected = 0; break; }
            else { rp_sleep(1500); continue; }
        }
        if (last < 0 || T < last - 1 || T > last + 8) {   /* primera vez o seek: contexto de los ultimos 20 s */
            LWP_MutexLock(mtx); head = count = 0; gen++; LWP_MutexUnlock(mtx);
            rp_n = 0; fetched_hi = T - 20;
            if (!rp_window(T - 20, T + 1)) { if (++fails >= 3) { snprintf(status, sizeof status, "%s", T("No se pudo cargar el chat del VOD.")); connected = 0; break; } rp_sleep(1500); last = -1; continue; }
            fetched_hi = T + 1; fails = 0;
            dlog("chat VOD: contexto en %llds, %d mensajes", T - rp_t0, rp_n);
        }
        last = T;
        if (fetched_hi < T + RP_AHEAD && rp_n < RP_MAX - 40) {
            if (rp_window(fetched_hi, fetched_hi + RP_WIN)) { fetched_hi += RP_WIN; fails = 0; }
            else if (++fails >= 6) { snprintf(status, sizeof status, "%s", T("No se pudo cargar el chat del VOD.")); connected = 0; break; }
            else rp_sleep(1500);
        }
        {   /* mostrar lo que ya paso (hasta 30 de golpe: el anillo guarda 24) */
            int k = 0; while (k < rp_n && rp_buf[k].t <= T) k++;
            int from = k > 30 ? k - 30 : 0;
            for (int i = from; i < k; i++) push_full(rp_buf[i].name, rp_buf[i].text, rp_buf[i].color, rp_buf[i].id, rp_buf[i].uid, rp_buf[i].badge, 0, 0);
            if (k) { memmove(rp_buf, rp_buf + k, (rp_n - k) * sizeof(rpmsg_t)); rp_n -= k; }
        }
        rp_sleep(fetched_hi < T + RP_AHEAD ? 100 : 300);
    }
    return NULL;
}
static void *rp_thread(void *a) { rp_body(a); rp_net_close(); rp_done = 1; return NULL; }
static void rp_halt(void) { rp_cancel = 1; stop_bounded(&rp_th, &rp_run, &rp_done, &rp_zom, "chat_stop/repeticion"); }
/* main.c: antes de chat_start() de un VOD, "armar" la repeticion (canal, inicio de la emision UTC, duracion); chat_arm_replay(0, ...) la apaga */
void chat_arm_replay(unsigned long channel_id, const char *start_time, int duration) {
    rp_mode = channel_id != 0; rp_cid = channel_id; rp_dur = duration; rp_t0 = start_time ? rp_epoch(start_time) : 0;
    if (channel_id) dlog("chat VOD: armado canal %lu inicio '%s' (%lld) dur %d", channel_id, start_time ? start_time : "-", rp_t0, duration);
}
static void rp_launch(void) {
    if (!reap(&rp_zom, &rp_done)) return;
    if (!mtx_ok) { LWP_MutexInit(&mtx, false); mtx_ok = 1; }
    clear_messages(); poll_clear(); LWP_MutexLock(mtx); emo_n = 0; LWP_MutexUnlock(mtx);
    rp_n = 0; rp_cancel = 0; status[0] = 0; connected = 1;
    if (!rp_cid || !rp_t0) { dlog("chat VOD: sin canal u hora de inicio"); snprintf(status, sizeof status, "%s", T("Este VOD no tiene chat guardado.")); connected = 0; return; }
    rp_run = 1; rp_done = 0;
    if (LWP_CreateThread(&rp_th, rp_thread, NULL, NULL, 128 * 1024, 48) < 0) { rp_run = 0; rp_done = 1; rp_th = LWP_THREAD_NULL; }
}
int chat_gen(void){return gen;}
const char *chat_status(void){return status;}
int chat_connected(void){return connected;}
int chat_get(tchat_t *out,int max){chat_retry_pending();if(!mtx_ok)return 0;LWP_MutexLock(mtx);int i,n=count<max?count:max;for(i=0;i<n;i++)out[i]=ring[(head+count-n+i)%NMSG];LWP_MutexUnlock(mtx);return n;}

void chat_local_echo(const char*name,const char*text){if(mtx_ok)push_full(name,text,"#53FC18",NULL,0,my_badges,1,0);}
int chat_send_text(const char*text){(void)text;return 0;}

#ifdef AUTOTEST_SOAK
static const char *soak_em[]={
"[emote:1579033:emojiAstonished]",
"[emote:1579036:emojiBlowKiss]",
"[emote:1579038:emojiXEyes]",
"[emote:1579040:emojiCrying]",
"[emote:1579041:emojiDisappoint]",
"[emote:1579042:emojiDisguise]",
"[emote:1579044:emojiEnraged]",
"[emote:1579045:emojiExcited]",
"[emote:1579046:emojiGrimacing]",
"[emote:1579047:emojiHeartEyes]",
"[emote:1579050:emojiLaughing]",
"[emote:1579051:emojiMoneyEyes]",
"[emote:1579052:emojiPleading]",
"[emote:1579054:emojiEyeRoll]",
"[emote:1579055:emojiSmerking]",
"[emote:1579057:emojiSmiling]",
"[emote:1579058:emojiStarEyes]",
"[emote:1579059:emojiSwearing]",
"[emote:1579061:emojiUnamused]",
"[emote:1579062:emojiVomiting]",
"[emote:1730752:emojiAngel]",
"[emote:1730753:emojiAngry]",
"[emote:1730754:emojiAwake]",
"[emote:1730755:emojiBubbly]",
"[emote:1730756:emojiCheerful]",
"[emote:1730758:emojiClown]",
"[emote:1730759:emojiCool]",
"[emote:1730760:emojiCrave]",
"[emote:1730761:emojiCry]",
"[emote:1730762:emojiCurious]",
"[emote:1730765:emojiCute]",
"[emote:1730767:emojiDead]",
"[emote:1730768:emojiDevil]",
"[emote:1730769:emojiDJ]",
"[emote:1730770:emojiDown]",
"[emote:1730772:emojiFire]",
"[emote:1730774:emojiGamer]",
"[emote:1730775:emojiGlass]",
"[emote:1730776:emojiGoofy]",
"[emote:1730782:emojiGramps]",
"[emote:1730785:emojiGrin]",
"[emote:1730786:emojiGrumpy]",
"[emote:1730787:emojiHappy]",
"[emote:1730788:emojiHmm]",
"[emote:1730789:emojiKing]",
"[emote:1730790:emojiKiss]",
"[emote:1730791:emojiLady]",
"[emote:1730792:emojiLoading]",
"[emote:1730794:emojiLol]",
"[emote:1730796:emojiMan]",
"[emote:1730798:emojiNo]",
"[emote:1730799:emojiOof]",
"[emote:1730800:emojiOooh]",
"[emote:1730802:emojiOuch]",
"[emote:1730803:emojiRich]",
"[emote:1730807:emojiShocked]",
"[emote:1730825:emojiSleep]",
"[emote:1730827:emojiSmart]",
"[emote:1730829:emojiSorry]",
"[emote:1730830:emojiStare]",
"[emote:1730831:emojiWink]",
"[emote:1730834:emojiYay]",
"[emote:1730835:emojiYes]",
"[emote:1730839:emojiYuh]",
"[emote:1730840:emojiYum]",
"[emote:2208368:benjazbenji]",
"[emote:2335847:benjazRanita]",
"[emote:2335856:benjazAngry]",
"[emote:2335900:benjazKiss]",
"[emote:2753685:benjazabuelorecio]",
"[emote:3328338:benjazabueloteton]",
"[emote:3328340:benjazpuchitoxd]",
"[emote:3328342:benjazxdddddd]",
"[emote:3328343:benjazrage]",
"[emote:3328352:benjazpapitayuncabro]",
"[emote:3421179:benjazrata]"};
/* soak: 3 emotes animados distintos por mensaje, rotando por toda la lista */
void chat_test_soak(int k){char t[400];int n=sizeof(soak_em)/sizeof(soak_em[0]);if(!mtx_ok)return;
 snprintf(t,sizeof t,"soak %d %s texto %s y %s",k,soak_em[(k*3)%n],soak_em[(k*3+1)%n],soak_em[(k*3+2)%n]);
 push_full("Soak",t,"#53FC18","s",k,0,0,0);}
#endif
#ifdef AUTOTEST_EMOTES
void chat_test_inject(void){if(!mtx_ok)return;
 /* v1.8.1: muchos emotes en un mensaje (antes: solo 8 con imagen y se cortaba a 200 bytes) + fichas rotas: nunca se ve "[emote:ID:nombre]" */
 push_full("Muchos12","[emote:1730752:emojiAngel] [emote:1730753:emojiAngry] [emote:1730754:emojiAwake] [emote:1730755:emojiBubbly] [emote:1730756:emojiCheerful] [emote:1730758:emojiClown] [emote:1730759:emojiCool] [emote:1730760:emojiCrave] [emote:1730761:emojiCry] [emote:1730762:emojiCurious] [emote:1730765:emojiCute] [emote:1730767:emojiDead] fin","#53FC18","m12",12,0,0,0);
 { static const char *const q[]={"1730768:emojiDevil","1730769:emojiDJ","1730770:emojiDown","1730772:emojiFire","1730774:emojiGamer","1730775:emojiGlass","1730776:emojiGoofy","1730782:emojiGramps","1730785:emojiGrin","1730786:emojiGrumpy","1730787:emojiHappy","1730788:emojiHmm","1730789:emojiKing","1730790:emojiKiss","1730791:emojiLady","1730792:emojiLoading","1730794:emojiLol","1730796:emojiMan","1730798:emojiNo","1730799:emojiOof","1730800:emojiOooh","1730802:emojiOuch","1730803:emojiRich","1730807:emojiShocked","1730825:emojiSleep","1730827:emojiSmart","1730829:emojiSorry","1730830:emojiStare"};
   char t[1024]="";for(unsigned k=0;k<sizeof(q)/sizeof(q[0]);k++){char w[64];snprintf(w,sizeof(w),"%s[emote:%s]",k?" ":"",q[k]);strcat(t,w);}   /* ~760 bytes crudos: mas de lo que Kick permite (500), a proposito */
   push_full("Muchos28",t,"#00BFFF","m28",28,0,0,0);
   char c[160];snprintf(c,sizeof(c),"cortado [emote:1730831:emojiWink] [emote:1730834:emojiYay] [emote:1730835:emojiYe");push_full("Cortado",c,"#FF7A00","mc",29,0,0,0);
   push_full("NombreLargo","[emote:1730835:emojiYesaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa] [emote:abc:SinId] [emote:99999] fin","#FFD700","ml",30,0,0,0);}
 push_full("PruebaEmotes","hola [emote:39261:emoteA] estatico, [emote:37226:emoteB] y GIF [emote:4148074:emoteGif] con texto largo para ver como se corta la linea","#53FC18","t1",1,0,0,0);
 push_full("Otro","[emote:39261:emoteA][emote:39261:emoteA] [emote:37226:emoteB]","#FF7A00","t2",2,0,0,0);
 /* emotes grandes (GIF con primer cuadro >64 KB, 100-400 KB en total) */
 push_full("Grandes","[emote:5746500:big0] [emote:5746501:big1] [emote:5746502:big2] [emote:6491735:big3] [emote:5756632:big4] fin","#00BFFF","t3",3,0,0,0);
 /* v1.6 (ronda 3): "collectibles" (premios diarios de Kick): llegan como [emote:ID:collectiblesX], no figuran en /emotes/<canal>; PNG paleta / GIF 128 px */
 push_full("Coleccionables","[emote:6406308:collectiblesRichy] [emote:5747996:collectiblesGoldenKEKW] [emote:6406302:collectiblesCashMoneyAnis] fin","#FFD700","t4",4,0,0,0);}
#endif
