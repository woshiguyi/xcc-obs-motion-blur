/* 相处OBS实时动态模糊 installer UI (modified 2026-12-30, rebrand only). Runs inside WebView2;
   all real work (finding OBS, copying files, elevation) happens in the native
   host. Messages: page -> host are "cmd\targ..." strings, host -> page are JSON. */
const REDUCE = false; // animations always play, even with "reduce motion" (user request)
function fx(el,b){const base=getComputedStyle(el).filter;return `blur(${b}px)${base&&base!=="none"?" "+base:""}`;}
const $ = s=>document.querySelector(s), $$ = s=>[...document.querySelectorAll(s)];
const host = window.chrome && window.chrome.webview;
function send(...parts){ if(host) host.postMessage(parts.map(String).join("\t")); }
function esc(s){return String(s).replace(/[&<>"]/g,c=>({"&":"&amp;","<":"&lt;",">":"&gt;",'"':"&quot;"}[c]));}

/* logos: pre-scaled to the exact CSS width (1x) and twice that (2x screens) */
const LOGO={
  xcc:{240:"assets/logo-xcc-240.png",480:"assets/logo-xcc-480.png"},
  xccdone:{180:"assets/logo-xcc-180.png",360:"assets/logo-xcc-360.png"}};
$$("img[data-logo]").forEach(i=>{const s=LOGO[i.dataset.logo],w=+i.dataset.w;i.src=s[w];if(s[w*2])i.srcset=`${s[w]} 1x, ${s[w*2]} 2x`;i.style.width=w+"px";i.style.height="auto";});
$$("[data-mask]").forEach(m=>{const [n,w]=m.dataset.mask.split(":");const u=`url("${LOGO[n][w]}")`;m.style.webkitMaskImage=u;m.style.maskImage=u;});
/* background light trails: long thin streaks at random heights, pink or ice blue, the
   faster ones longer and fainter (like real motion blur) */
(function(){const b=$("#bokeh");for(let i=0;i<18;i++){const e=document.createElement("i");const fast=Math.random();
  const w=Math.round(90+fast*260), h=(1.5+Math.random()*3).toFixed(1), c=Math.random()<.55?"255,150,200":"110,205,255";
  e.style.cssText=`top:${(4+Math.random()*92).toFixed(1)}%;width:${w}px;--h:${h}px;--c:${c};--o:${(.35+(1-fast)*.4).toFixed(2)};animation-duration:${(3.2+(1-fast)*5).toFixed(1)}s;animation-delay:-${(Math.random()*9).toFixed(1)}s;filter:blur(${h>3?1.5:.6}px)`;
  b.appendChild(e);}})();
function anim(el,frames,opt){ if(REDUCE||!el.animate) return {finished:Promise.resolve(),set onfinish(f){f&&f();}}; return el.animate(frames,opt); }

/* ---------- window chrome: drag, minimise, close ---------- */
$("#titlebar").addEventListener("mousedown",e=>{ if(e.button===0&&!e.target.closest(".ctl")) send("drag"); });
$("#btnMin").onclick=()=>send("min");
$("#btnClose").onclick=()=>send("close");

/* ---------- sliding capsule ---------- */
function slidePill(pill, target, instant){
  const l=target.offsetLeft, w=target.offsetWidth;
  const from={l:parseFloat(pill.dataset.l||l), w:parseFloat(pill.dataset.w||w)};
  pill.dataset.l=l; pill.dataset.w=w;
  pill.style.transform=`translateX(${l}px)`; pill.style.width=w+"px"; pill.style.left="0";
  if(instant||(from.l===l&&from.w===w)) return;
  const minL=Math.min(from.l,l), span=Math.max(from.l+from.w,l+w)-minL;
  anim(pill,[{transform:`translateX(${from.l}px)`,width:from.w+"px"},
             {transform:`translateX(${minL}px)`,width:span*0.86+"px",offset:.35},
             {transform:`translateX(${l}px)`,width:w+"px"}],{duration:620,easing:SPRING});
}

/* ---------- pages ---------- */
let cur=0, installing=false;
function refreshSteps(instant){const on=$(`#steps span[data-s="${cur}"]`); if(on) slidePill($("#stepPill"),on,instant);}
function stagger(page){
  const items=page.querySelectorAll(".h1,.sub,.feat,.reqs,.doc,.agree,.label,.opt,.chk,.how>div,.ring,.track,.xccdone,.okchip,.aftersale,.actions");
  items.forEach((el,i)=>anim(el,[{opacity:0,transform:"translateY(12px) scale(.985)"},{opacity:1,transform:"none"}],
    {duration:700,delay:40+i*42,easing:SPRING,fill:"backwards"}));
}
function go(n,instant){n=+n; if(n===cur||installing&&n!==4&&n!==5) return;
  const dir=n>cur?1:-1, out=$(".page.on"), inn=$(`.page[data-p="${n}"]`);
  cur=n;
  $$("#steps span[data-s]").forEach(s=>{const k=+s.dataset.s;s.className=k<n?"done":k===n?"on":"";});
  refreshSteps(instant);
  const enter=()=>{ if(out) out.classList.remove("on"); inn.classList.add("on");
    if(!instant){anim(inn,[{opacity:0,transform:`translateX(${30*dir}px)`,filter:"blur(8px)"},{opacity:1,transform:"none",filter:"blur(0px)"}],{duration:720,easing:SPRING});stagger(inn);}
    onEnter(n); };
  if(out&&!instant){ anim(out,[{opacity:1,transform:"none",filter:"blur(0px)"},{opacity:0,transform:`translateX(${-24*dir}px) scale(.985)`,filter:"blur(6px)"}],
      {duration:190,easing:"cubic-bezier(.4,0,1,1)"}).onfinish=enter; }
  else enter();
}
function onEnter(n){
  if(n===3){ send("recheck"); showChecks(); }
  if(n===5) celebrate();
}
document.addEventListener("click",e=>{const g=e.target.closest("[data-go]");if(g&&!g.disabled)go(g.dataset.go);});

/* page 2: agreement */
const agree=$("#agree");
agree.onclick=e=>{e.preventDefault();agree.classList.toggle("on");$("#agreeNext").disabled=!agree.classList.contains("on");};
$("#openObs").onclick=e=>{e.preventDefault();e.currentTarget.classList.toggle("on");};

/* ---------- page 3: OBS list and checks (filled by the host's "env") ---------- */
let env=null, chosen=null, obsList=[];
const OBS_ICON='<span class="app"><svg viewBox="0 0 24 24"><rect x="3" y="5" width="18" height="12" rx="2"/><path d="M8 20h8"/></svg></span>';
function renderObs(){
  const box=$("#opts"), add=$("#btnBrowse");
  box.querySelectorAll(".opt:not(.add)").forEach(o=>o.remove());
  obsList.forEach((o,i)=>{
    const el=document.createElement("div");
    el.className="opt"+(o.ok?"":" dis")+(chosen===o.path?" on":"");
    el.innerHTML=`<span class="radio"></span>${OBS_ICON}<div><b>OBS Studio ${esc(o.version||"?")}</b><small>${esc(o.path)}</small></div><span class="tagc">${esc(o.ok?o.kind:"版本过低")}</span>`;
    el.onclick=()=>{ if(!o.ok) return; chosen=o.path; renderObs(); updateInstall(); };
    box.insertBefore(el,add);
  });
  const n=obsList.length;
  $("#obsCount").textContent=n?`已找到 ${n} 个 OBS`:"没有自动找到 OBS";
  $("#obsSub").textContent=n?"已为你找到电脑上的 OBS，选一个即可。":"请点下面的按钮，手动选择 OBS 的安装文件夹（里面有 bin、data、obs-plugins）。";
}
$("#btnBrowse").onclick=()=>send("browse");
function setCheck(id,level,text){const c=$(id);c.dataset.r=level;c.querySelector("span:last-child").textContent=text;}
function showChecks(){const items=$$("#checks .chk");items.forEach(c=>c.className="chk wait");
  if(!env) return;
  items.forEach((c,i)=>setTimeout(()=>{if(cur!==3)return;c.className="chk pop "+(c.dataset.r||"ok");},380+i*300));}
function updateInstall(){
  const o=obsList.find(x=>x.path===chosen);
  setCheck("#ckObs", o?(o.ok?"ok":"bad"):"warn", o?(o.version||"?"):"未选择");
  if(cur===3){const c=$("#ckObs");c.className="chk "+c.dataset.r;}
  const hint=$("#installHint");
  if(env&&!env.payload){hint.textContent=env.payloadError;hint.classList.add("err");}
  else{hint.textContent="需要管理员权限时会弹出确认";hint.classList.remove("err");}
  $("#btnInstall").disabled=!(env&&env.payload&&o&&o.ok);
}
function applyEnv(e){
  env=e; if(e.version) $("#ver").textContent="v"+e.version;
  obsList=e.obs||[];
  if(!chosen||!obsList.some(o=>o.path===chosen&&o.ok)){const first=obsList.find(o=>o.ok);chosen=first?first.path:null;}
  renderObs();
  setCheck("#ckGpu",e.gpu.level,e.gpu.text);
  setCheck("#ckDrv",e.driver.level,e.driver.text);
  setCheck("#ckRun",e.obsRunning?"warn":"ok",e.obsRunning?"运行中，安装前需要关闭":"未运行");
  updateInstall();
  if(e.agreement){const d=$("#doc");d.textContent=e.agreement;d.style.whiteSpace="pre-wrap";}
  $("#btnGuide").style.display=e.guide?"":"none";
  if(cur===3) showChecks();
}

/* ---------- sheet ---------- */
let sheetOk=null;
function sheet(title,text,okText,onOk){$("#sheetTitle").textContent=title;$("#sheetText").textContent=text;$("#sheetOk").textContent=okText;sheetOk=onOk;
  const s=$("#sheet");s.classList.add("on");anim(s.querySelector(".box"),[{opacity:0,transform:"scale(.92) translateY(10px)"},{opacity:1,transform:"none"}],{duration:600,easing:SPRING});}
function closeSheet(){$("#sheet").classList.remove("on");}
$("#sheetCancel").onclick=closeSheet;
$("#sheetOk").onclick=()=>{closeSheet();if(sheetOk)sheetOk();};

/* ---------- page 4: install ---------- */
$("#btnInstall").onclick=()=>{ if(chosen) send("install",chosen); };
const STEP_TEXT=["正在检测环境…","正在复制插件文件…","正在校验文件…"];
function paintProgress(p,step,text){const C=364.4;$("#ringBar").style.strokeDashoffset=C*(1-p/100);$("#pct").textContent=Math.round(p);
  $("#substep").textContent=text||STEP_TEXT[step]||"";
  $$("#track div").forEach((d,i)=>d.className=(i<step||p>=100)?"done":i===step?"now":"");}
function startInstall(){installing=true;const pr=$("#prog");pr.classList.remove("fail");$("#progTitle").textContent="正在安装 相处OBS实时动态模糊";
  $("#progHint").textContent="安装过程中请不要关闭此窗口";$("#progHint").classList.remove("err");$("#btnBack").style.display="none";$("#btnRetry").style.display="none";
  paintProgress(0,0);go(4);}
function failInstall(msg){installing=false;$("#prog").classList.add("fail");$("#progTitle").textContent="安装没有完成";$("#substep").textContent=msg;
  $("#progHint").textContent="遇到问题？运行收集日志.bat，把桌面上的 zip 留好排查";$("#progHint").classList.add("err");
  $("#btnBack").style.display="";$("#btnRetry").style.display="";}
$("#btnBack").onclick=()=>{installing=false;go(3);};
let installTarget=null;
$("#btnRetry").onclick=()=>{ const t=installTarget||chosen; if(t) send("install",t); };

/* ---------- page 5 ---------- */
let doneInfo=null;
$("#btnFinish").onclick=()=>send("finish",$("#openObs").classList.contains("on")?1:0);
$("#btnGuide").onclick=()=>send("guide");
function celebrate(){const tri=$("#xccdone");tri.classList.remove("go");void tri.offsetWidth;tri.classList.add("go");
  anim(tri,[{transform:"scale(.55) rotate(-10deg)",opacity:0,filter:"blur(6px)"},{transform:"none",opacity:1,filter:"blur(0px)"}],{duration:1000,easing:SPRING_BOUNCE});
  const ok=$("#okchip");ok.classList.remove("go");void ok.offsetWidth;ok.classList.add("go");
  const b=$("#burst");b.innerHTML="";
  for(let i=0;i<22;i++){const s=document.createElement("span");s.textContent=i%3?"♥":"✦";
    s.style.color=["#ff5fa2","#ff8cc0","#7fd8ff","#3fcf9b"][i%4];s.style.fontSize=(10+Math.random()*10)+"px";b.appendChild(s);
    const a=-Math.PI/2+(Math.random()-.5)*Math.PI*1.5, d=70+Math.random()*80;
    s.animate([{transform:"translate(-50%,-50%) scale(.2)",opacity:0},{opacity:1,offset:.15},
      {transform:`translate(calc(-50% + ${Math.cos(a)*d}px),calc(-50% + ${Math.sin(a)*d}px)) scale(1) rotate(${(Math.random()-.5)*90}deg)`,opacity:1,offset:.7},
      {transform:`translate(calc(-50% + ${Math.cos(a)*d*1.1}px),calc(-50% + ${Math.sin(a)*d*1.1+30}px)) scale(.8)`,opacity:0}],
      {duration:1300+Math.random()*500,delay:300+Math.random()*150,easing:"cubic-bezier(.2,.7,.3,1)",fill:"both"});}
  anim($("#logo .tilt"),[{translate:"0 0",rotate:"0deg"},{translate:"0 -14px",rotate:"-3deg",offset:.3},{translate:"0 0",rotate:"0deg"}],{duration:1000,delay:300,easing:SPRING_BOUNCE});
}

/* ---------- messages from the host ---------- */
if(host) host.addEventListener("message",ev=>{const m=ev.data;
  switch(m.type){
  case "env": applyEnv(m); break;
  case "obsAdded":{const i=obsList.findIndex(o=>o.path===m.obs.path); if(i<0) obsList.push(m.obs); else obsList[i]=m.obs;
    if(m.obs.ok) chosen=m.obs.path; renderObs(); updateInstall(); break;}
  case "obsInvalid": sheet("这不是 OBS 的文件夹","没有在“"+m.path+"”里找到 bin\\64bit\\obs64.exe。请选择 OBS 的安装文件夹，里面有 bin、data、obs-plugins 三个文件夹。","重新选择",()=>send("browse")); break;
  case "needClose":{const target=m.obs||chosen; sheet("请先关闭 OBS","OBS 正在运行，插件文件被占用。请完全关闭 OBS（包括右下角托盘里的图标），然后点“继续安装”。","继续安装",()=>{ if(target) send("install",target); }); break;}
  case "started": installTarget=m.obs||chosen; startInstall(); break;
  case "progress": paintProgress(m.pct,m.step,m.text); break;
  case "done":
    if(!m.ok){ failInstall(m.message); break; }
    installing=false; paintProgress(100,3,"安装完成");
    $("#okCount").textContent=`· ${m.files} 个文件已校验`;
    $("#doneSub").textContent=`已装到 OBS Studio ${m.obsVersion}。打开 OBS 后这样添加：`;
    setTimeout(()=>{installing=false;go(5);},700); break;
  }
});

/* ---------- pointer: parallax, glass highlight, card tilt ---------- */
const win=$("#win");
win.addEventListener("pointermove",e=>{const r=win.getBoundingClientRect();
  win.style.setProperty("--px",((e.clientX-r.left)/r.width-.5).toFixed(3));
  win.style.setProperty("--py",((e.clientY-r.top)/r.height-.5).toFixed(3));
  $$("#win .glass").forEach(g=>{const b=g.getBoundingClientRect();g.style.setProperty("--lx",(e.clientX-b.left)+"px");g.style.setProperty("--ly",(e.clientY-b.top)+"px");});});
win.addEventListener("pointerleave",()=>{win.style.setProperty("--px",0);win.style.setProperty("--py",0);});
$$(".feat").forEach(f=>{f.addEventListener("pointermove",e=>{const b=f.getBoundingClientRect();const x=(e.clientX-b.left)/b.width-.5,y=(e.clientY-b.top)/b.height-.5;
    f.style.transform=`rotateY(${x*10}deg) rotateX(${-y*10}deg) translateZ(6px)`;});
  f.addEventListener("pointerleave",()=>f.style.transform="");});

/* copy WeChat ID (through the host: the clipboard API needs focus WebView2 may not have) */
$$(".cr[data-copy]").forEach(b=>b.onclick=()=>{const id=b.dataset.copy,cp=b.querySelector(".cp");
  send("copy",id);
  b.classList.add("done");cp.textContent="已复制 ✓";anim(cp,[{transform:"scale(.6)"},{transform:"none"}],{duration:650,easing:SPRING_BOUNCE});
  clearTimeout(b._t);b._t=setTimeout(()=>{b.classList.remove("done");cp.textContent="复制";},1800);});

/* ---------- opening animation ---------- */
function intro(){
  anim(win,[{opacity:0,transform:"scale(.97)",filter:"blur(10px)"},{opacity:1,transform:"none",filter:"blur(0px)"}],{duration:900,easing:SPRING_SOFT});
  anim($("#brand"),[{opacity:0,transform:"translateX(-18px)"},{opacity:1,transform:"none"}],{duration:900,delay:120,easing:SPRING,fill:"backwards"});
  anim($("#content"),[{opacity:0,transform:"translateX(18px)"},{opacity:1,transform:"none"}],{duration:900,delay:180,easing:SPRING,fill:"backwards"});
  anim($("#logoBob"),[{opacity:0,transform:"translateY(26px) scale(.82) rotateY(-28deg)",filter:"blur(8px)"},{opacity:1,transform:"none",filter:"blur(0px)"}],{duration:1300,delay:280,easing:SPRING_BOUNCE,fill:"backwards"});
  anim($("#logo .aura"),[{opacity:0,transform:"scale(.6)"},{opacity:1,transform:"none"}],{duration:1200,delay:200,easing:SPRING_SOFT,fill:"backwards"});
  /* `translate`, not `transform`: the wordmark letters keep their italic skew while they rise in */
  $$("#wm .spd, #wm .w, #wm small, #brand .tag, #contact, #brand .sig, #brand .foot").forEach((el,i)=>anim(el,[{opacity:0,translate:"0 8px",filter:fx(el,4)},{opacity:1,translate:"0 0",filter:fx(el,0)}],{duration:800,delay:560+i*70,easing:SPRING,fill:"backwards"}));
  /* the wordmark arrives fast from the left with a short blur trail (speed) */
  anim($("#wm"),[{opacity:0,translate:"-46px 0",filter:"blur(6px)"},{opacity:1,translate:"0 0",filter:"blur(0px)"}],{duration:700,delay:520,easing:SPRING,fill:"backwards"});
  const p=$(".page.on"); if(p) stagger(p);
}
go(1,true);
requestAnimationFrame(()=>{intro();send("ready");});
