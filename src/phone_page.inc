// The page the phone opens (served by phonecam.cpp). Two raw literals: MSVC caps one at ~16 KB.
const char kPage[] = R"PG(<!doctype html>
<html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no">
<title>Simple Camera</title>
<style>
*{box-sizing:border-box;-webkit-user-select:none;user-select:none;-webkit-tap-highlight-color:transparent}
html,body{margin:0;height:100%;background:#0d0f12;color:#e8eaed;font:15px/1.35 system-ui,sans-serif;overflow:hidden;touch-action:none}
#home{position:absolute;inset:0;display:flex;flex-direction:column;align-items:center;justify-content:center;gap:16px;padding:24px;text-align:center}
h1{margin:0;font-size:24px;font-weight:600;letter-spacing:.3px}
.sub{color:#9aa0a6;font-size:13px}
.dot{display:inline-block;width:10px;height:10px;border-radius:50%;background:#e54848;margin-right:8px;vertical-align:middle;flex:none}
.dot.on{background:#3ccf6e}
button{font:inherit;color:#fff;background:#2a2f36;border:0;border-radius:12px;padding:12px 16px;touch-action:none}
#start{background:#2f7cf6;font-size:18px;padding:16px 34px;border-radius:14px}
#start:disabled{background:#3a3f46;color:#8a9099}
#note{color:#f0b14a;max-width:560px;font-size:13px;min-height:1em}
#ui{position:absolute;inset:0;display:none}
#ui.on{display:block}
.glass{background:rgba(10,12,16,.55);-webkit-backdrop-filter:blur(6px);backdrop-filter:blur(6px)}
#bar{position:absolute;left:12px;top:10px;right:120px;display:flex;align-items:center;padding:8px 12px;border-radius:12px;font-size:14px}
#stat{white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
#stat.rec{color:#ff6b6b;font-weight:600}
#cal{position:absolute;right:12px;top:10px;padding:9px 14px}
#rec{position:absolute;right:22px;top:50%;width:84px;height:84px;margin-top:-42px;border-radius:50%;border:4px solid #fff;padding:0;background:rgba(0,0,0,.3)}
#rec::after{content:"";position:absolute;left:10px;top:10px;right:10px;bottom:10px;border-radius:50%;background:#e33;transition:all .15s}
#rec.on::after{left:22px;top:22px;right:22px;bottom:22px;border-radius:6px}
#hold{position:absolute;right:12px;bottom:14px;width:108px;height:64px;font-weight:600;letter-spacing:1px}
#hold.on{background:#f0a020;color:#111}
#zoom{position:absolute;left:12px;top:64px;bottom:84px;width:64px;border-radius:14px;display:flex;flex-direction:column;align-items:center;padding:8px 0;gap:6px;font-size:12px}
#zoom input{writing-mode:vertical-lr;direction:rtl;flex:1;width:36px;accent-color:#2f7cf6}
#fovv{font-size:14px;font-weight:600}
#row{position:absolute;left:12px;right:140px;bottom:14px;display:flex;gap:8px;align-items:center;flex-wrap:wrap}
#row button{padding:10px 12px;min-width:46px}
#row .sel{background:#2f7cf6}
#row .lbl{color:#c8ccd2;font-size:12px;margin:0 2px 0 6px}
</style></head><body>
<div id="home">
 <h1>Simple Camera</h1>
 <div class="sub">Your phone as the in-game camera</div>
 <div><span class="dot" id="hdot"></span><span id="hconn">Connecting to Simple Camera...</span></div>
 <button id="start">Start phone camera</button>
 <div class="sub">Hold the phone in landscape. Move slowly at first so AR tracking can lock on.</div>
 <div id="note"></div>
</div>
<div id="ui">
 <div id="bar" class="glass"><span class="dot" id="dot"></span><span id="stat"></span></div>
 <button id="cal" class="glass">Recenter</button>
 <div id="zoom" class="glass"><span id="fovv">50&deg;</span><input id="fov" type="range" min="10" max="100" step="0.5" value="50"><span>FOV</span></div>
 <button id="rec"></button>
 <button id="hold" class="glass">HOLD</button>
 <div id="row"><button id="exit" class="glass">Exit</button><span class="lbl">Scale</span></div>
</div>
<canvas id="c" style="display:none"></canvas>
)PG"
R"PG(<script>
'use strict';
const $=id=>document.getElementById(id);
let ws=null,wsOk=false,st={},session=null,ref=null,gl=null,tracked=false,fovTouched=false;
let lostSince=0,lostShown=false; // the warning waits 0.5 s: brief ARCore dropouts are normal
const SCALES=[1,2,5,10,25];
const row=$('row');
const scaleBtns=SCALES.map(v=>{const b=document.createElement('button');b.className='glass';b.textContent=v+'x';
 b.onclick=()=>send('S '+v);row.appendChild(b);return b;});
const lvl=document.createElement('button');lvl.className='glass';lvl.textContent='Level';
lvl.onclick=()=>send('L '+(st.lockRoll?0:1));row.appendChild(lvl);
const mv=document.createElement('button');mv.className='glass';mv.textContent='Walk';
mv.onclick=()=>send('M '+(st.move?0:1));row.appendChild(mv);

function connect(){
 try{ws=new WebSocket('ws://'+location.host+'/ws');}catch(e){setTimeout(connect,1000);return;}
 ws.onopen=()=>{wsOk=true;paint();};
 ws.onclose=()=>{wsOk=false;paint();setTimeout(connect,1000);};
 ws.onerror=()=>{};
 ws.onmessage=e=>{let s;try{s=JSON.parse(e.data);}catch(_){return;}st=s;
  if(!fovTouched&&st.fov){$('fov').value=st.fov;$('fovv').textContent=Math.round(st.fov)+'°';}paint();};
}
function send(s){if(ws&&ws.readyState===1&&ws.bufferedAmount<16384)ws.send(s);}
function fmtT(s){const m=Math.floor(s/60);return m+':'+(s%60).toFixed(1).padStart(4,'0');}
function note(t){$('note').textContent=t;}

function paint(){
 $('dot').classList.toggle('on',wsOk&&!!st.drive);$('hdot').classList.toggle('on',wsOk);
 $('hconn').textContent=wsOk?'Connected to Simple Camera':'Not connected: is the game running with Simple Camera?';
 let t,rec=false;
 if(!wsOk)t='Not connected to the game';
 else if(!st.cam)t='Turn on Free Camera or Camera Sequence in the game';
 else if(st.rec){t='REC  '+fmtT(st.recT);rec=true;}
 else if(st.hold)t='Holding: move freely, release to continue';
 else t='Live';
 if(session&&lostShown)t+='  ·  AR tracking lost: aim the phone at the room (not the monitor), keep it lit, move slower';
 if(wsOk&&st.msg)t+='  ·  '+st.msg;
 const s=$('stat');s.textContent=t;s.classList.toggle('rec',rec);
 $('rec').classList.toggle('on',!!st.rec);
 scaleBtns.forEach((b,i)=>b.classList.toggle('sel',Math.abs((st.scale||1)-SCALES[i])<1e-3));
 lvl.classList.toggle('sel',!!st.lockRoll);
 mv.textContent=st.move?'Aim only':'Walk';mv.classList.toggle('sel',!st.move);
 scaleBtns.forEach(b=>b.style.display=st.move?'none':'');
}

async function start(){
 note('');
 if(!navigator.xr){note('WebXR is not available. Open this page in Chrome as http://localhost:'+location.port+' (through adb reverse) so Chrome treats it as secure.');return;}
 let ok=false;try{ok=await navigator.xr.isSessionSupported('immersive-ar');}catch(e){}
 if(!ok){note('AR is not available: update "Google Play Services for AR" from the Play Store, and open the page as localhost.');return;}
 $('start').disabled=true;
 try{
  session=await navigator.xr.requestSession('immersive-ar',{requiredFeatures:['local'],optionalFeatures:['dom-overlay'],domOverlay:{root:$('ui')}});
 }catch(e){$('start').disabled=false;note('Could not start AR: '+e.message);return;}
 gl=$('c').getContext('webgl',{xrCompatible:true,alpha:true,antialias:false});
 session.updateRenderState({baseLayer:new XRWebGLLayer(session,gl)});
 ref=await session.requestReferenceSpace('local');
 ref.addEventListener('reset',()=>send('Z'));
 session.addEventListener('end',()=>{session=null;tracked=false;send('Z');$('ui').classList.remove('on');
  $('home').style.display='';$('start').disabled=false;paint();});
 $('ui').classList.add('on');$('home').style.display='none';
 session.requestAnimationFrame(frame);
 paint();
}

function frame(t,f){
 const s=f.session;s.requestAnimationFrame(frame);
 const L=s.renderState.baseLayer;gl.bindFramebuffer(gl.FRAMEBUFFER,L.framebuffer);
 gl.clearColor(0,0,0,0);gl.clear(gl.COLOR_BUFFER_BIT);
 const p=f.getViewerPose(ref);
 const tr=!!p&&!p.emulatedPosition;
 tracked=tr;if(tr)lostSince=0;else if(!lostSince)lostSince=t;
 const show=!tr&&lostSince>0&&t-lostSince>500;if(show!==lostShown){lostShown=show;paint();}
 if(!p)return;
 const a=p.transform.position,o=p.transform.orientation;
 send('P '+t.toFixed(2)+' '+a.x.toFixed(4)+' '+a.y.toFixed(4)+' '+a.z.toFixed(4)+' '+
  o.x.toFixed(5)+' '+o.y.toFixed(5)+' '+o.z.toFixed(5)+' '+o.w.toFixed(5)+' '+(tr?1:0));
}

$('ui').addEventListener('beforexrselect',e=>e.preventDefault());
$('start').onclick=start;
$('rec').onclick=()=>send('R');
$('cal').onclick=()=>send('C');
$('exit').onclick=()=>{if(session)session.end();};
const hold=$('hold');
hold.onpointerdown=e=>{try{hold.setPointerCapture(e.pointerId);}catch(_){}hold.classList.add('on');send('H 1');};
const release=()=>{if(hold.classList.contains('on')){hold.classList.remove('on');send('H 0');}};
hold.onpointerup=release;hold.onpointercancel=release;hold.onlostpointercapture=release;
$('fov').oninput=e=>{fovTouched=true;const v=+e.target.value;$('fovv').textContent=Math.round(v)+'°';send('F '+v);};
connect();paint();
</script></body></html>
)PG";
