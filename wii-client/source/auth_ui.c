#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <gccore.h>
#include <wiiuse/wpad.h>
#include "tv.h"
#include "mem2.h"
#include "emote_text.h"
#include "auth.h"
#include "qrcodegen.h"
#include "tvlink.h"
void tvlink_screen(void);
/* v1.7: foco con la cruceta (izq/arriba = anterior, der/abajo = siguiente, A = pulsar) ademas del puntero IR.
 * El foco solo cuenta si se uso la cruceta o si no hay puntero; mover el puntero lo apaga. */
typedef struct{int foc,dp,px,py;}nav_t;
static int nav_step(nav_t*n,u32 d,const int*ids,int cnt){
 if(n->px==-9999){n->px=in_ptr.x;n->py=in_ptr.y;}
 else if(abs(in_ptr.x-n->px)>16||abs(in_ptr.y-n->py)>16){n->dp=0;n->px=in_ptr.x;n->py=in_ptr.y;}
 if(n->foc>=cnt){n->foc=cnt-1;}
 if(n->foc<0){n->foc=0;}
 if(d&(WPAD_BUTTON_LEFT|WPAD_BUTTON_UP)){n->foc=(n->foc+cnt-1)%cnt;n->dp=1;}
 if(d&(WPAD_BUTTON_RIGHT|WPAD_BUTTON_DOWN)){n->foc=(n->foc+1)%cnt;n->dp=1;}
 return(n->dp||!in_ptr.valid)?ids[n->foc]:-1;
}
#define OX ((SCR_W-640)/2)
static void wrap(int x,int y,const char*s,int w,u32 color){char**lines;int n=ui_wrap(&font_body,s,w,&lines);for(int i=0;i<n;i++){gfx_text(&font_body,x,y+i*20,lines[i],color);free(lines[i]);}free(lines);}
void qr_draw(const char*url){uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(20)],tmp[sizeof(qr)];if(!url[0]||!qrcodegen_encodeText(url,tmp,qr,qrcodegen_Ecc_LOW,1,20,qrcodegen_Mask_AUTO,true))return;int n=qrcodegen_getSize(qr),scale=220/(n+8),x=42+OX+(220-(n+8)*scale)/2,y=100;gfx_rect(x,y,(n+8)*scale,(n+8)*scale,0xffffff);for(int j=0;j<n;j++)for(int i=0;i<n;i++)if(qrcodegen_getModule(qr,i,j))gfx_rect(x+(i+4)*scale,y+(j+4)*scale,scale,scale,0);}
void auth_screen(void){int out=0;nav_t nv={0,0,-9999,0};   /* tras Cerrar sesion se muestra el estado, no el aviso de red */
 thumbs_pause(1);ui_set_backdrop(NULL);ui_overlay_enter();
 if(auth_due())auth_ensure();
 if(auth_configured()&&!auth_ready()&&!auth_has_session()&&!auth_url()[0]){gfx_clear(C_BG);ui_panel(20+OX,20,600,440,T("Iniciar sesión"));ui_spinner(120,200,24);gfx_text_c(&font_bold,SCR_W/2,260,T("Preparando QR de autorización..."),C_TEXT);ui_present();auth_begin();}
 while(SYS_MainLoop()&&!ui_quit){u32 d=in_poll();ui_begin(d);if(d&(WPAD_BUTTON_B|WPAD_BUTTON_HOME))break;auth_poll();
 enum{NB_NEW,NB_OUT,NB_TV,NB_REN,NB_BACK,NB_N};int ids[NB_N],nid=0,hit[NB_N]={0},any=0;
 if(auth_configured()){ids[nid++]=NB_NEW;ids[nid++]=NB_OUT;}
#ifndef WII_TWITCH_AUTH
 ids[nid++]=NB_TV;
#endif
 if(auth_has_session())ids[nid++]=NB_REN;
 ids[nid++]=NB_BACK;
 int fc=nav_step(&nv,d,ids,nid);
#ifdef AUTH_PUBLIC_MOCK
 auth_test_stage=auth_ready()?15:14;
#endif
 gfx_clear(C_BG);ui_panel(20+OX,20,600,440,T("Iniciar sesión - escaneá y autorizá"));
#ifdef AUTH_MOCK
 gfx_text_c(&font_bold,SCR_W/2,72,T("SIMULACIÓN LOCAL - CUENTA Y SERVIDORES FALSOS"),C_WARN);
#else
 gfx_text_c(&font_small,SCR_W/2,72,T("No se piden Client IDs ni contraseñas de cuenta en la Wii."),C_DIM);
#endif
 if(!auth_configured()){
  gfx_icon(IC_USER,150+OX,180,64,C_ACCENT);gfx_text_fit(&font_title,270+OX,105,T("Sin configurar"),C_WARN,326);
  wrap(270+OX,150,T("Versión sin configurar por el desarrollador. El desarrollador debe completar la configuración de login y recompilar. No tenes que crear una app ni ingresar IDs."),315,C_TEXT);
  wrap(44+OX,290,T("Este paquete de prueba tiene las constantes de publicación vacías. No se puede inventar un QR de autorización válido."),550,C_DIM);
 }else if(auth_ready()){
  gfx_icon(IC_USER,150+OX,180,64,C_ACCENT);gfx_text_c(&font_small,150+OX,240,T("Cuenta conectada"),C_DIM);gfx_text_fit(&font_title,282+OX,104,auth_login(),C_ACCENT,310);
  wrap(282+OX,150,T("Listo. En el directo: 1 = escribir. Seguir y Suscribirse abren la web oficial en el teléfono (la API oficial no permite seguir desde apps)."),300,C_TEXT);
 }else if(auth_url()[0]){
  qr_draw(auth_url());gfx_text_fit(&font_title,282+OX,104,auth_code(),C_ACCENT,310);
#ifdef WII_TWITCH_AUTH
  wrap(282+OX,150,T("Escaneá el QR, iniciá sesión en Twitch y autorizá TwitchWii. También podés abrir twitch.tv/activate y escribir este código."),300,C_TEXT);
  wrap(282+OX,260,T("Conexión directa a Twitch. Permisos: chat y lectura de Seguidos."),300,C_DIM);
#else
  wrap(282+OX,150,T("Escaneá el QR o abrí el link de abajo en el navegador del teléfono o la PC. Iniciá sesión en Kick, aprobá y volvé a la Wii."),300,C_TEXT);
  wrap(282+OX,244,T("Opcional: Cuenta TV (puntos) suma los puntos del canal, las recompensas diarias y los beneficios de tu cuenta."),300,C_DIM);
#endif
  gfx_text_fit(&font_small,42+OX,310,auth_url(),C_DIM,556);
 }else if(out){gfx_icon(IC_USER,150+OX,180,64,C_ACCENT);wrap(282+OX,145,T("Sesión cerrada. Pulsá Nuevo QR para volver a iniciar sesión."),300,C_TEXT);
 }else{gfx_icon(IC_USER,150+OX,180,64,C_ACCENT);wrap(282+OX,145,T("No se obtuvo un QR. Revisá Internet y pulsá Nuevo QR. Si sigue fallando, contactá al desarrollador."),300,C_TEXT);}
 gfx_rrect(34+OX,332,572,30,8,C_PANEL2,255);gfx_text_fit(&font_small,44+OX,340,auth_status(),C_TEXT,552);
 if(auth_configured()){
  hit[NB_NEW]=ui_button(42+OX,382,168,32,T("Nuevo QR"),IC_NEXT,BS_ACCENT,fc==NB_NEW);
  hit[NB_OUT]=ui_button(220+OX,382,170,32,T("Cerrar sesión"),IC_STOP,BS_NORMAL,fc==NB_OUT);
 }
 if(auth_has_session())hit[NB_REN]=ui_button(42+OX,424,270,28,T("Renovar sesión"),IC_NEXT,BS_NORMAL,fc==NB_REN);
#ifndef WII_TWITCH_AUTH
 hit[NB_TV]=ui_button(400+OX,382,198,32,T("Cuenta TV (puntos)"),IC_USER,BS_NORMAL,fc==NB_TV);
#endif
 hit[NB_BACK]=ui_button(436+OX,424,162,28,T("Volver"),IC_BACK,BS_NORMAL,fc==NB_BACK);
 for(int i=0;i<NB_N;i++)any|=hit[i];
 if(!any&&(d&WPAD_BUTTON_A)&&fc>=0)hit[fc]=1;   /* A sobre el boton con foco (cruceta) */
 ui_present();
 if(hit[NB_NEW]){out=0;auth_begin();}
 if(hit[NB_OUT]){auth_logout();out=1;}
 if(hit[NB_REN])auth_refresh_now();
 if(hit[NB_BACK])break;
#ifndef WII_TWITCH_AUTH
 if(hit[NB_TV])tvlink_screen();
#endif
 }
ui_overlay_leave();}
#ifndef WII_TWITCH_AUTH
/* v1.7: vincular la cuenta como la app de TV de Kick (QR que se aprueba en la app del telefono).
 * Esa sesion se usa al pedir los VODs, asi se abren los que son solo para suscriptores.
 * v1.8: es la opcion secundaria "Cuenta TV (puntos)"; el login web (QR de arriba) sigue siendo el predeterminado.
 * Tambien trae el saldo de puntos del canal y las recompensas diarias (points.c). kick.com/tv/login no tiene pagina
 * web (404 en el navegador): solo lo abre la app oficial de Kick del telefono. */
void tvlink_screen(void){nav_t nv={0,0,-9999,0};
 if(tvlink_ready())tvlink_check_async();   /* en segundo plano: B y la cruceta responden aunque Kick no conteste */
 else if(!tvlink_url()[0])tvlink_begin();
 while(SYS_MainLoop()&&!ui_quit){u32 d=in_poll();ui_begin(d);if(d&(WPAD_BUTTON_B|WPAD_BUTTON_HOME))break;
  int r=tvlink_poll();
  if(r==2)tvlink_begin();   /* la cuenta guardada ya no valia: se pide un codigo nuevo, como antes */
  static const int ids[2]={0,1};   /* 0 = Nuevo codigo / Desvincular, 1 = Volver */
  int fc=nav_step(&nv,d,ids,2);
  gfx_clear(C_BG);ui_panel(20+OX,20,600,440,T("Cuenta TV (puntos y beneficios)"));
  if(tvlink_ready()){
   gfx_icon(IC_USER,150+OX,180,64,C_ACCENT);gfx_text_c(&font_small,150+OX,240,T("Cuenta vinculada"),C_DIM);gfx_text_fit(&font_title,282+OX,104,tvlink_name()[0]?tvlink_name():"Kick",C_ACCENT,310);
   wrap(282+OX,150,T("Con esta cuenta la app usa los beneficios de tu cuenta, como los VODs solo para suscriptores, y en los directos muestra tus puntos del canal y las recompensas diarias."),300,C_TEXT);
  }else if(tvlink_url()[0]){
   qr_draw(tvlink_url());gfx_text_fit(&font_title,282+OX,104,tvlink_code(),C_ACCENT,310);
   wrap(282+OX,150,T("Abrí el QR con la app oficial de Kick del teléfono (con sesión iniciada). En un navegador no funciona: da error 404. Confirmá el código y aprobalo."),300,C_TEXT);
   wrap(282+OX,260,T("Es el mismo método que usa la app oficial de Kick para TV. No se escribe ninguna contraseña en la Wii."),300,C_DIM);
  }else{gfx_icon(IC_USER,150+OX,180,64,C_ACCENT);wrap(282+OX,145,T("El código venció. Pulsá Nuevo código para probar otra vez."),300,C_TEXT);}
  gfx_rrect(34+OX,332,572,30,8,C_PANEL2,255);gfx_text_fit(&font_small,44+OX,340,tvlink_status(),C_TEXT,552);
  int act=!tvlink_ready()?ui_button(42+OX,382,190,32,T("Nuevo código"),IC_NEXT,BS_ACCENT,fc==0):ui_button(42+OX,382,190,32,T("Desvincular"),IC_STOP,BS_NORMAL,fc==0);
  int back=ui_button(436+OX,416,162,30,T("Volver"),IC_BACK,BS_NORMAL,fc==1);
  if(!act&&!back&&(d&WPAD_BUTTON_A)&&fc>=0){if(fc==0)act=1;else back=1;}   /* A sobre el boton con foco (cruceta) */
  ui_present();
  if(act){if(tvlink_ready())tvlink_logout();else tvlink_begin();}
  if(back)break;
 }
 tvlink_cancel();
}
#endif
/* tecla Emotes del teclado (grilla con imagenes) y vista previa con imagenes */
#define KB_PREV_TAIL 300
static const char *kb_chan;
static int kb_emote(char*out,int cap){if(!emote_pick(kb_chan,out,cap))return 0;size_t n=strlen(out);while(n&&out[n-1]==' ')out[--n]=0;return n>0;}
static int kb_preview(const char*buf,int x,int y,int w){if(!strstr(buf,"[emote"))return -1;
 /* solo se ve el final del campo; nunca se parte en medio de un [emote:ID:nombre] (se veria el id) */
 static tchat_t m;emote_parse_preview(emote_text_preview_tail(buf,KB_PREV_TAIL),&m);return emote_preview_draw(&m,x,y,w);}
static void append(char*text,size_t cap,const char*add){size_t n=strlen(text);if(n&&text[n-1]!=' '&&n+1<cap){text[n++]=' ';text[n]=0;}if(n+strlen(add)<cap)strcat(text,add);else ui_toast(T("No entra: el mensaje llegaría al máximo de 500 bytes."));}
static int pick_mention(char*out,size_t cap){static tchat_t msgs[24] KW_MEM2_BSS("chat_mention");int n=chat_get(msgs,24),k=0;static char names[24][28];char*items[24];
 for(int i=n-1;i>=0;i--){if(msgs[i].sys||!msgs[i].name[0])continue;int dup=0;for(int j=0;j<k;j++)if(!strcmp(names[j],msgs[i].name))dup=1;if(dup||!strcasecmp(msgs[i].name,auth_login()))continue;snprintf(names[k],28,"%s",msgs[i].name);items[k]=names[k];k++;}
 if(!k){ui_toast(T("Todavía no hay nadie en el chat para mencionar."));return 0;}int sel=0;if(sui_list(T("Mencionar a..."),T("A: elegir   B: volver"),items,k,&sel)!=WPAD_BUTTON_A)return 0;snprintf(out,cap,"@%s ",names[sel]);return 1;}
void auth_compose_ex(const char *channel,unsigned long broadcaster,const char*reply_id,const char*reply_name,const char*prefill){
 (void)reply_id;
 if(!auth_ready()){ui_toast(T("Primero iniciá sesión en Ajustes"));return;}
#ifndef WII_TWITCH_AUTH
 if(!auth_scope("chat:write")){sui_message(T("Escribir"),T("Tu sesión no tiene permiso para escribir en el chat. Cerrá sesión y volvé a entrar para aprobarlo."));return;}
#endif
 ui_overlay_enter();
 char text[501]="",hint[192],title[96];snprintf(text,sizeof(text),"%s",prefill?prefill:"");
 (void)reply_name;snprintf(title,sizeof(title),"%s",T("Escribir en el chat"));
 snprintf(hint,sizeof(hint),T("Cuenta: %s / #%s. Después de Listo elegís Enviar, emote o mención. Máx. 500 bytes."),auth_login(),channel);
 int sel=0;
 for(;;){
#ifdef AUTH_MOCK
  auth_test_stage=4;
#endif
  kb_chan=channel;sui_kb_emote_hook=kb_emote;sui_kb_preview=kb_preview;
  int ok=sui_text_input_ex(title,hint,text,500,T("Listo"),T("Escribí tu mensaje"));
  sui_kb_emote_hook=NULL;sui_kb_preview=NULL;
#ifdef AUTH_MOCK
  auth_test_stage=5;
#endif
  if(!ok)break;
  for(;;){
   char it0[600],shown[TC_TEXT],*items[5];emote_text_plain(text,shown,sizeof(shown));snprintf(it0,sizeof(it0),T("Enviar\n%s"),shown[0]?shown:T("(vacío)"));
   items[0]=it0;items[1]=T("Agregar emote\nEmotes del canal y los vistos en el chat");items[2]=T("Mencionar a alguien\nInserta @usuario");items[3]=T("Seguir editando");items[4]=T("Descartar mensaje");
   u32 r=sui_list(title,T("A: elegir   B: seguir editando"),items,5,&sel);
   if(r==WPAD_BUTTON_HOME){memset(text,0,sizeof(text));ui_overlay_leave();return;}
   if(r!=WPAD_BUTTON_A||sel==3)break;
   if(sel==4){memset(text,0,sizeof(text));ui_overlay_leave();return;}
   if(sel==1){char add[160];if(emote_pick(channel,add,sizeof(add)))append(text,sizeof(text),add);continue;}
   if(sel==2){char add[40];if(pick_mention(add,sizeof(add)))append(text,sizeof(text),add);continue;}
   {size_t n=strlen(text);while(n&&text[n-1]==' ')text[--n]=0;}   /* sin el espacio que deja el selector */
   if(!auth_message_valid(text)){ui_toast(T("Mensaje vacío, muy largo o con caracteres de control. No enviado."));break;}
#ifdef WII_TWITCH_AUTH
   if(!chat_send_text(text))ui_toast(T("No enviado: chat conectando, ocupado o límite de frecuencia."));else ui_toast(T("En cola IRC. Un aviso del servidor puede rechazarlo."));
   memset(text,0,sizeof(text));ui_overlay_leave();return;
#else
   if(auth_kick_send(broadcaster,text)){chat_local_echo(auth_login(),text);ui_toast(auth_status());memset(text,0,sizeof(text));ui_overlay_leave();return;}
   sui_message(T("No enviado"),auth_status());break;
#endif
  }
 }
 memset(text,0,sizeof(text));
 ui_overlay_leave();
}
void auth_compose(const char *channel,unsigned long broadcaster){auth_compose_ex(channel,broadcaster,NULL,NULL,NULL);}

#ifdef TEST_KBEMO   /* solo pruebas: abre el teclado del chat con 20 emotes ya puestos (vista previa) y luego la lista "Enviar" con el texto */
#include "dlog.h"
void auth_kb_test(void){
 static const char *const q[]={"1730752:emojiAngel","1730753:emojiAngry","1730754:emojiAwake","1730755:emojiBubbly","1730756:emojiCheerful","1730758:emojiClown","1730759:emojiCool","1730760:emojiCrave","1730761:emojiCry","1730762:emojiCurious","1730765:emojiCute","1730767:emojiDead","1730768:emojiDevil","1730769:emojiDJ","1730770:emojiDown","1730772:emojiFire","1730774:emojiGamer","1730775:emojiGlass","1730776:emojiGoofy","1730782:emojiGramps"};
 static char text[501];int len=0;text[0]=0;
 for(unsigned k=0;k<sizeof(q)/sizeof(q[0]);k++){char id[24],nm[48],w[128];const char*c=strchr(q[k],':');snprintf(id,sizeof(id),"%.*s",(int)(c-q[k]),q[k]);snprintf(nm,sizeof(nm),"%s",c+1);if(emote_text_wire(id,nm,w,sizeof(w)))emote_text_insert(text,500,&len,w);}
 dlog("kbtest: texto de %d bytes con 20 emotes",len);
 kb_chan="xqc";sui_kb_emote_hook=kb_emote;sui_kb_preview=kb_preview;
 int ok=sui_text_input_ex("Escribir en el chat","TEST_KBEMO",text,500,"Listo","Escribí tu mensaje");
 sui_kb_emote_hook=NULL;sui_kb_preview=NULL;
 dlog("kbtest: teclado devolvio %d (%d bytes)",ok,(int)strlen(text));
 if(ok){char it0[600],shown[TC_TEXT],*items[2];emote_text_plain(text,shown,sizeof(shown));snprintf(it0,sizeof(it0),"Enviar\n%s",shown);items[0]=it0;items[1]=(char*)"Seguir editando";int sel=0;sui_list("Escribir en el chat","A: elegir   B: seguir editando",items,2,&sel);}
}
#endif
