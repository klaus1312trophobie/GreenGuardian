#pragma once
#include <Arduino.h>

// Dashboard of the camera hub (served at "/"). Self-contained: no internet needed.
const char INDEX_HTML[] PROGMEM = R"rawliteral(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta name="theme-color" content="#0a120c">
<title>Green Guardian</title>
<link rel="icon" href="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 100 100'><text y='.9em' font-size='90'>🌿</text></svg>">
<style>
:root{--bg:#0a120c;--card:#12201599;--card2:#0d1810;--line:#24402a;--line2:#2f5236;--green:#5fd068;--lime:#b5e655;--gold:#f5c542;--red:#ff6b5b;--blue:#58b8ff;--txt:#e6f2e7;--mut:#8fae94}
*{box-sizing:border-box}
html{scroll-behavior:smooth}
body{margin:0;font-family:system-ui,-apple-system,Segoe UI,Roboto,sans-serif;color:var(--txt);font-variant-numeric:tabular-nums;
 background:radial-gradient(circle at 12% -8%,#1f4426 0,transparent 46%),radial-gradient(circle at 105% 105%,#243a1b 0,transparent 42%),var(--bg);min-height:100vh}
#bgleaf{position:fixed;right:-80px;bottom:-60px;width:440px;opacity:.045;pointer-events:none;z-index:0}
.wrap{max-width:1180px;margin:auto;padding:18px 16px 26px;position:relative;z-index:1}
header{display:flex;align-items:center;gap:14px;margin-bottom:14px}
header svg{width:52px;height:52px;flex:none;filter:drop-shadow(0 0 10px #5fd06866);animation:sway 6s ease-in-out infinite;transform-origin:50% 90%}
@keyframes sway{50%{transform:rotate(-6deg)}}
h1{margin:0;font-size:1.65rem;letter-spacing:.4px;background:linear-gradient(90deg,var(--green),var(--lime),var(--gold));-webkit-background-clip:text;background-clip:text;color:transparent}
.sub{color:var(--mut);font-size:.88rem}
.clock{margin-left:auto;text-align:right;color:var(--mut);font-size:.85rem;white-space:nowrap}
#clock{font-size:1.25rem;color:var(--txt);font-weight:600}
.dot{display:inline-block;width:8px;height:8px;border-radius:50%;background:var(--mut);margin-right:6px;vertical-align:1px}
.dot.on{background:var(--green);box-shadow:0 0 8px var(--green)}.dot.off{background:var(--red)}
.banner{display:flex;align-items:center;gap:10px;padding:12px 16px;border-radius:14px;margin-bottom:14px;font-weight:600;border:1px solid var(--line);background:#173a1d99;transition:background .4s,border-color .4s}
.banner.warn{background:#3b3314b3;border-color:#6d5c20}
.banner.bad{background:#401915b3;border-color:#7c3029;animation:glow 2.4s ease-in-out infinite}
@keyframes glow{50%{box-shadow:0 0 0 4px #ff6b5b1f}}
.card{background:var(--card);border:1px solid var(--line);border-radius:18px;padding:16px;backdrop-filter:blur(6px);min-width:0}
.card h2{margin:0 0 12px;font-size:.78rem;text-transform:uppercase;letter-spacing:1.5px;color:var(--mut);font-weight:600}
.kpis{display:grid;grid-template-columns:repeat(4,1fr);gap:14px;margin-bottom:14px}
.kpi{text-align:center;transition:transform .2s,border-color .2s}
.kpi:hover{transform:translateY(-2px);border-color:var(--line2)}
.gauge{position:relative;width:136px;height:136px;margin:0 auto 8px}
.gauge svg{width:100%;height:100%;overflow:visible}
.ring-bg{fill:none;stroke:#ffffff10;stroke-width:9}
.ring{fill:none;stroke-width:9;stroke-linecap:round;transform:rotate(-90deg);transform-origin:50% 50%;transition:stroke-dasharray .9s cubic-bezier(.3,.7,.3,1),stroke .4s}
.mark{fill:none;stroke:var(--red);stroke-width:13;transform:rotate(-90deg);transform-origin:50% 50%}
.gv{position:absolute;inset:0;display:flex;flex-direction:column;align-items:center;justify-content:center}
.val{font-size:2rem;font-weight:700;line-height:1}
.unit{font-size:.9rem;color:var(--mut);margin-left:2px;font-weight:500}
.hint{font-size:.84rem;color:var(--mut)}
.trend{font-size:.78rem;color:var(--mut);margin-top:3px;min-height:1.1em}
.up{color:var(--gold)}.dn{color:var(--blue)}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(320px,1fr));gap:14px}
.wide{grid-column:1/-1}
@media(min-width:700px){.span2{grid-column:span 2}}
.chead{display:flex;align-items:center;justify-content:space-between;gap:10px;margin-bottom:6px}
.chead h2{margin:0}
.seg{display:inline-flex;background:var(--card2);border:1px solid var(--line);border-radius:10px;padding:2px}
.seg button{background:none;border:0;color:var(--mut);padding:5px 12px;border-radius:8px;font-weight:600;cursor:pointer;margin:0}
.seg button.on{background:#2f7d38;color:#fff}
.legend{display:flex;gap:14px;font-size:.82rem;color:var(--mut);margin:4px 0 6px;flex-wrap:wrap}
.legend i{display:inline-block;width:12px;height:3px;border-radius:2px;margin-right:6px;vertical-align:middle}
canvas{width:100%;height:270px;display:block;touch-action:pan-y}
.camwrap{position:relative;border-radius:14px;overflow:hidden;border:1px solid var(--line);background:#050806;margin:0 auto 12px;aspect-ratio:4/3;max-height:72vh}
#camImg{width:100%;height:100%;object-fit:contain;display:block;cursor:zoom-in}
#camImg:not([src]){visibility:hidden}
.camtag{position:absolute;left:10px;top:10px;background:#0a120ccc;border:1px solid var(--line);border-radius:9px;padding:4px 9px;font-size:.8rem;color:var(--txt)}
.camdark{position:absolute;inset:0;display:none;align-items:center;justify-content:center;flex-direction:column;gap:6px;color:var(--mut);font-weight:600;background:radial-gradient(circle,#0a120c00 0,#0a120c99 70%);pointer-events:none}
.camdark span{font-size:2.2rem}
.camdark.show{display:flex}
.camempty{position:absolute;inset:0;display:flex;align-items:center;justify-content:center;color:var(--mut)}
#camBig{position:fixed;inset:0;background:#000;z-index:20;display:none;overflow:auto;cursor:zoom-out}
#camBig.show{display:flex}
#camBig img{margin:auto;max-width:100%;max-height:100%;object-fit:contain}
table{width:100%;border-collapse:collapse;font-size:.95rem}
td,th{padding:7px 4px;border-bottom:1px solid var(--line);text-align:right}
td:first-child,th:first-child{text-align:left;color:var(--mut)}
th{color:var(--mut);font-weight:500;font-size:.8rem}
.lo{color:var(--blue)}.hi{color:var(--gold)}
button{background:#2f7d38;color:#fff;border:0;border-radius:12px;padding:10px 14px;font-weight:600;cursor:pointer;margin:4px 4px 0 0;font-size:.9rem;transition:filter .15s,transform .1s}
button:hover{filter:brightness(1.15)}button:active{transform:scale(.97)}
button.alt{background:#1d3b22;border:1px solid var(--line)}
button.warn{background:#7a5b14}
button.big{width:100%;padding:16px;font-size:1.05rem;margin:2px 0 10px;background:linear-gradient(135deg,#2f7d38,#3f9a48);box-shadow:0 6px 18px #2f7d3833}
button.big small{display:block;font-weight:500;opacity:.85;font-size:.8rem;margin-top:2px}
.btns{display:flex;flex-wrap:wrap;margin-top:8px}
input{background:var(--card2);color:var(--txt);border:1px solid var(--line);border-radius:10px;padding:8px;width:84px;font:inherit}
label{display:flex;justify-content:space-between;align-items:center;margin:8px 0;color:var(--mut)}
.kv{display:flex;justify-content:space-between;gap:12px;padding:6px 0;border-bottom:1px dashed var(--line);font-size:.9rem}
.kv span:first-child{color:var(--mut);white-space:nowrap}
.kv span:last-child{text-align:right;overflow-wrap:anywhere}
.since{color:var(--mut);font-size:.85rem;margin-top:8px}
.sys{display:grid;grid-template-columns:1fr 1fr;gap:0 22px}
.sys h3{margin:4px 0 4px;font-size:.85rem;color:var(--txt)}
.ev{max-height:340px;overflow:auto;padding-right:4px}
.ev div{display:flex;gap:12px;padding:6px 0;border-bottom:1px dashed var(--line);font-size:.86rem}
.ev span:first-child{color:var(--mut);white-space:nowrap;min-width:96px}
#toast{position:fixed;bottom:20px;left:50%;transform:translateX(-50%) translateY(120px);background:#1d3b22;border:1px solid var(--green);padding:12px 18px;border-radius:12px;transition:.3s;z-index:9;max-width:92vw}
#toast.show{transform:translateX(-50%) translateY(0)}
footer{text-align:center;color:var(--mut);font-size:.8rem;margin:22px 0 6px}
@media(max-width:900px){.kpis{grid-template-columns:repeat(2,1fr)}}
@media(max-width:560px){.wrap{padding:14px 12px 20px}h1{font-size:1.35rem}.sub{display:none}header svg{width:42px;height:42px}
 .kpis{gap:10px}.card{padding:13px;border-radius:16px}.gauge{width:112px;height:112px}.val{font-size:1.6rem}.sys{grid-template-columns:1fr}canvas{height:230px}
 .grid{grid-template-columns:1fr}}
</style>
</head>
<body>
<svg id="bgleaf" viewBox="-60 -70 120 100"></svg>
<div class="wrap">
<header>
 <svg id="logo" viewBox="-60 -70 120 100"></svg>
 <div><h1>Green Guardian</h1><div class="sub">Cannabis Grow Monitor &middot; growing strong since boot</div></div>
 <div class="clock"><div id="clock">--:--</div><div><span class="dot" id="connDot"></span><span id="conn">connecting...</span></div></div>
</header>

<div id="banner" class="banner">🌱 Loading grow data...</div>

<section class="kpis">
 <div class="card kpi"><h2>💧 Soil Moisture</h2><div class="gauge" id="g-soil"></div><div class="hint" id="h-soil">--</div><div class="trend" id="t-soil"></div></div>
 <div class="card kpi"><h2>🌡️ Temperature</h2><div class="gauge" id="g-temp"></div><div class="hint" id="h-temp">--</div><div class="trend" id="t-temp"></div></div>
 <div class="card kpi"><h2>💨 Air Humidity</h2><div class="gauge" id="g-hum"></div><div class="hint" id="h-hum">--</div><div class="trend" id="t-hum"></div></div>
 <div class="card kpi"><h2>🍃 VPD (Leaf)</h2><div class="gauge" id="g-vpd"></div><div class="hint" id="h-vpd">--</div><div class="trend" id="t-vpd"></div></div>
</section>

<div class="grid">
 <div class="card wide">
  <div class="chead"><h2>📈 History</h2><div class="seg" id="range"><button data-h="24">24 h</button><button data-h="48">48 h</button></div></div>
  <div class="legend"><span><i style="background:var(--green)"></i>Soil %</span><span><i style="background:var(--gold)"></i>Temp °C</span><span><i style="background:var(--blue)"></i>Humidity %</span><span><i style="background:var(--red)"></i>Water threshold</span></div>
  <canvas id="chart"></canvas>
 </div>

 <div class="card wide" id="camCard" style="display:none">
  <h2>📷 Tent Camera</h2>
  <div class="camwrap">
   <div class="camempty" id="camEmpty">no picture yet</div>
   <img id="camImg" alt="Tent camera picture" crossorigin="anonymous" onclick="camZoom(true)" onload="camLoaded()" onerror="camErr()">
   <div class="camtag" id="camTag" style="display:none"></div>
   <div class="camdark" id="camDark"><span>🌙</span>Lights off – the plants are sleeping</div>
  </div>
  <div class="kv"><span>Camera</span><span id="camState">--</span></div>
  <div class="kv"><span>Telegram photo</span><span id="camTg">--</span></div>
  <div class="btns">
  <button class="alt" onclick="camLoad(true)">🔄 New picture</button>
  <button class="alt" onclick="camSend()">📨 Send to Telegram</button>
  <button class="alt" onclick="camOpen('/sd')">💾 SD card photos</button>
  <button class="alt" onclick="camOpen('/cam')">⚙️ Picture tuning</button>
  </div>
 </div>

 <div class="card">
  <h2>🚿 Water &amp; Soil Sensor</h2>
  <button class="big" onclick="post('/api/calibrate?type=wet','Did you just water thoroughly? The current reading will become 100%.')">💧 Just watered<small>&rarr; current reading = 100%</small></button>
  <div class="kv"><span>Last watered</span><span id="lastW">--</span></div>
  <div class="kv"><span>Sensor value</span><span id="raw">--</span></div>
  <div class="kv"><span>Temperature correction</span><span id="tcorr">--</span></div>
  <div class="kv"><span>Dry (0%) / Wet (100%)</span><span id="cal">--</span></div>
  <div class="btns">
  <button class="alt" onclick="post('/api/watered')">📝 Log watering</button>
  <button class="warn" onclick="post('/api/calibrate?type=dry','Is the sensor in completely DRY soil (or in the air)? The current reading will become 0%.')">🏜️ Set dry (0%)</button>
  </div>
 </div>

 <div class="card">
  <h2>🏆 Min / Max</h2>
  <table>
   <tr><th></th><th>Min</th><th>Now</th><th>Max</th></tr>
   <tr><td>Soil</td><td class="lo" id="sMin">--</td><td id="sNow">--</td><td class="hi" id="sMax">--</td></tr>
   <tr><td>Temp</td><td class="lo" id="tMin">--</td><td id="tNow">--</td><td class="hi" id="tMax">--</td></tr>
   <tr><td>Humidity</td><td class="lo" id="hMin">--</td><td id="hNow">--</td><td class="hi" id="hMax">--</td></tr>
  </table>
  <div class="since">Since: <span id="mmSince">--</span></div>
  <div class="btns"><button class="alt" onclick="post('/api/reset-minmax','Reset all min/max values?')">↺ Reset Min/Max</button></div>
 </div>

 <div class="card">
  <h2>⚙️ Settings &amp; Telegram</h2>
  <label>Water alert below (%)<input type="number" id="thr" min="5" max="95"></label>
  <label>Daily report hour (-1 = off)<input type="number" id="rep" min="-1" max="23"></label>
  <div class="btns">
  <button onclick="saveSettings()">💾 Save</button>
  <button class="alt" onclick="post('/api/telegram-test')">📨 Telegram test</button>
  </div>
  <div class="kv" style="margin-top:10px"><span>Telegram bot</span><span id="tg">--</span></div>
 </div>

 <div class="card">
  <h2>🔬 Climate Details</h2>
  <div class="kv"><span>Dew point</span><span id="dew">--</span></div>
  <div class="kv"><span>Heat index</span><span id="hix">--</span></div>
  <div class="kv"><span>VPD stage</span><span id="vstage">--</span></div>
  <div class="kv"><span>Climate sensor</span><span id="climS">--</span></div>
  <div class="kv"><span>Soil sensor</span><span id="soilS">--</span></div>
 </div>

 <div class="card span2">
  <h2>🛰️ System</h2>
  <div class="sys">
   <div>
    <h3>📷 Camera (hub)</h3>
    <div class="kv"><span>WiFi</span><span id="rssi">--</span></div>
    <div class="kv"><span>IP</span><span id="ip">--</span></div>
    <div class="kv"><span>Uptime</span><span id="up">--</span></div>
    <div class="kv"><span>Heap (min / block)</span><span id="heap">--</span></div>
    <div class="kv"><span>Firmware</span><span id="fw">--</span></div>
   </div>
   <div>
    <h3>📡 Sensor (ESP-NOW)</h3>
    <div class="kv"><span>Link</span><span id="sLink">--</span></div>
    <div class="kv"><span>Packets</span><span id="sTx">--</span></div>
    <div class="kv"><span>Uptime</span><span id="sUp">--</span></div>
    <div class="kv"><span>Last reset</span><span id="sRst">--</span></div>
    <div class="kv"><span>Firmware</span><span id="sFw">--</span></div>
   </div>
  </div>
  <div class="btns">
  <button class="alt" onclick="post('/api/sensor-ota?min=10','The sensor joins the WiFi for 10 minutes so it can be updated (greenguardian-sensor.local). Continue?')">⬆️ Sensor update mode</button>
  <button class="alt" onclick="post('/api/sensor-restart','Restart the sensor ESP?')">🔁 Restart sensor</button>
  </div>
 </div>

 <div class="card wide">
  <h2>📋 Events</h2>
  <div id="ev" class="ev">loading...</div>
 </div>
</div>
<footer>🌿 All values are 10-second averages &middot; Grow responsibly &middot; Green Guardian 🌿</footer>
</div>
<div id="toast"></div>
<div id="camBig" onclick="camZoom(false)"><img alt="Tent camera picture, full size"></div>

<script>
const $=id=>document.getElementById(id);
let D=null,H=[],HR=48;
try{HR=+localStorage.getItem('ggRange')||48;}catch(e){}

function leaf(){
 const L=[[0,58],[-35,50],[35,50],[-70,38],[70,38],[-108,20],[108,20]];
 let s='<g fill="#5fd068">';
 for(const[a,l]of L){const w=l*.2;
  s+=`<path transform="rotate(${a})" d="M0 0 Q${w} ${-l*.45} 0 ${-l} Q${-w} ${-l*.45} 0 0Z"/>`;}
 return s+'</g><rect x="-1.5" y="0" width="3" height="22" rx="1.5" fill="#3f9a48"/>';
}
$('logo').innerHTML=leaf();$('bgleaf').innerHTML=leaf();

const f=(v,d=1)=>v==null?'--':Number(v).toFixed(d);
const esc=t=>String(t).replace(/[&<>]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;'}[c]));
function ago(t,now){if(!t||!now)return'never';let s=now-t;if(s<3600)return Math.floor(s/60)+' min ago';if(s<86400)return Math.floor(s/3600)+' h ago';return Math.floor(s/86400)+' d '+Math.floor(s%86400/3600)+' h ago';}
function upt(s){const d=Math.floor(s/86400),h=Math.floor(s%86400/3600),m=Math.floor(s%3600/60);return(d?d+'d ':'')+h+'h '+m+'m';}
const short=s=>s.replace('vegetative','veg.').replace('flowering','flower');

// ring gauge, value in the middle; built once, then only updated (the ring glides)
function gauge(id,val,max,txt,unit,color,mark){
 const r=52,c=2*Math.PI*r,p=val==null?0:Math.max(0,Math.min(1,val/max)),el=$(id);
 if(!el.querySelector('.ring')){el.innerHTML=`<svg viewBox="0 0 120 120"><circle class="ring-bg" cx="60" cy="60" r="${r}"/>
  <circle class="ring" cx="60" cy="60" r="${r}" style="stroke-dasharray:0 ${c}"/><circle class="mark" cx="60" cy="60" r="${r}" style="stroke-dasharray:0 ${c}"/></svg>
  <div class="gv"><div class="val"></div></div>`;void el.offsetWidth;}
 const ring=el.querySelector('.ring');
 ring.setAttribute('stroke',color);ring.style.strokeDasharray=(c*p)+' '+c;
 el.querySelector('svg').style.filter='drop-shadow(0 0 6px '+color+')';
 const m=el.querySelector('.mark');   // small marker, e.g. the water threshold
 if(mark==null)m.style.strokeDasharray='0 '+c;else{const a=c*Math.max(0,Math.min(1,mark/max));m.style.strokeDasharray='0 '+Math.max(0,a-1)+' 2 '+c;}
 el.querySelector('.val').innerHTML=txt+'<span class="unit">'+unit+'</span>';
}

function tempHint(t){if(t==null)return'sensor error';if(t<18)return'🥶 too cold';if(t<=28)return'✅ comfy for the girls';if(t<=31)return'🌞 getting warm';return'🔥 too hot!';}
function humHint(h){if(h==null)return'sensor error';if(h<35)return'🏜️ very dry air';if(h<=70)return'✅ good range';return'🍄 mold risk';}
function soilHint(s,th){if(s==null)return'sensor error';if(s<th)return'🥵 thirsty – water now!';if(s<60)return'🙂 OK, water soon';return'💚 well hydrated';}
const tempCol=t=>t==null||t<18||t>31?'var(--red)':t>28?'#ff9f43':'var(--gold)';
const humCol=h=>h==null||h<35||h>70?'#ff9f43':'var(--blue)';
const vpdCol=v=>v==null?'var(--mut)':v<0.4||v>=1.6?'#ff9f43':'var(--lime)';

// change over the last hour from the history (one point every 5 min)
function trend(k,dec,unit,step){
 if(H.length<13)return'';const a=H[H.length-13],b=H[H.length-1];
 if(!a||!b||a[k]==null||b[k]==null||!a[0]||b[0]-a[0]>4500)return'';
 const d=b[k]-a[k];if(Math.abs(d)<step)return'→ steady (1 h)';
 return`<span class="${d>0?'up':'dn'}">${d>0?'▲ +':'▼ '}${d.toFixed(dec)}${unit}</span> in 1 h`;
}

function render(){
 const d=D,th=d.threshold,on=!d.sensor||d.sensor.online;
 gauge('g-soil',d.moisture,100,d.moisture==null?'--':d.moisture,'%',d.moisture!=null&&d.moisture<th?'var(--red)':'var(--green)',th);
 gauge('g-temp',d.temp,40,f(d.temp),'°C',tempCol(d.temp));
 gauge('g-hum',d.humidity,100,f(d.humidity),'%',humCol(d.humidity));
 gauge('g-vpd',d.vpd,2,f(d.vpd,2),'kPa',vpdCol(d.vpd));
 $('h-soil').textContent=soilHint(d.moisture,th);$('h-temp').textContent=tempHint(d.temp);
 $('h-hum').textContent=humHint(d.humidity);$('h-vpd').textContent=short(d.vpdStage);
 $('t-soil').innerHTML=trend(1,0,' %',2);$('t-temp').innerHTML=trend(2,1,' °C',0.3);$('t-hum').innerHTML=trend(3,1,' %',1.5);
 const m=d.minmax;
 $('sMin').textContent=f(m.soilMin,0)+'%';$('sNow').textContent=(d.moisture??'--')+'%';$('sMax').textContent=f(m.soilMax,0)+'%';
 $('tMin').textContent=f(m.tempMin)+'°';$('tNow').textContent=f(d.temp)+'°';$('tMax').textContent=f(m.tempMax)+'°';
 $('hMin').textContent=f(m.humMin)+'%';$('hNow').textContent=f(d.humidity)+'%';$('hMax').textContent=f(m.humMax)+'%';
 $('mmSince').textContent=m.since?new Date(m.since*1000).toLocaleString():'boot';
 const s=d.sensor||{},stemma=s.soil==='STEMMA',su=stemma?' counts':' mV';
 $('raw').textContent=d.soilRaw==null?'--':f(d.soilRaw,0)+su;$('cal').textContent=d.dryRaw+' / '+d.wetRaw+su;
 const tc=!stemma&&s.soilMvRaw!=null&&d.soilRaw!=null?Math.round(d.soilRaw-s.soilMvRaw):null;
 $('tcorr').textContent=tc==null?'--':(tc>0?'+':'')+tc+' mV (soil ≈ '+f(s.soilTemp)+' °C, ref. 24 °C)';
 $('lastW').textContent=ago(d.lastWatered,d.now);
 if(document.activeElement!==$('thr'))$('thr').value=th;
 if(document.activeElement!==$('rep'))$('rep').value=d.reportHour;
 $('tg').textContent=d.telegram?'✅ connected':'⚠️ not configured';
 $('dew').textContent=f(d.dewPoint)+' °C';$('hix').textContent=f(d.heatIndex)+' °C';$('vstage').textContent=d.vpdStage;
 $('climS').textContent=(s.climate||'DHT22')+(d.dhtErrors?' · '+d.dhtErrors+' read errors':' · no errors');
 $('soilS').textContent=stemma?'STEMMA (I2C)':'capacitive (analog)';
 $('rssi').textContent=d.rssi?d.rssi+' dBm · channel '+d.channel:'--';$('ip').textContent=d.ip;$('up').textContent=upt(d.uptime);
 $('heap').textContent=Math.round(d.freeHeap/1024)+' kB ('+Math.round(d.minHeap/1024)+' / '+Math.round(d.maxAlloc/1024)+')';
 $('fw').textContent=(d.firmware||'--')+(d.firmwareState&&d.firmwareState!=='confirmed'?' · '+d.firmwareState:'');
 $('sLink').innerHTML=s.online?'<span class="dot on"></span>online'+(s.wifi?' · in WiFi':''):(s.seenAgo>=0?'<span class="dot off"></span>offline · '+upt(s.seenAgo)+' ago':'<span class="dot off"></span>not seen yet');
 $('sTx').textContent=s.txOk!=null?s.txOk+' ok · '+(s.txFail+s.lost)+' lost':'--';
 $('sUp').textContent=s.uptime!=null?upt(s.uptime):'--';$('sRst').textContent=s.resetReason||'--';
 $('sFw').textContent=s.build?s.build+(s.probation?' · on probation':''):'--';
 $('clock').textContent=d.now?new Date(d.now*1000).toLocaleTimeString([],{hour:'2-digit',minute:'2-digit'}):'--:--';
 camRender();
 const b=$('banner');
 if(!on){b.className='banner bad';b.textContent='📡 Sensor not reachable – no current values';}
 else if(d.warmingUp){b.className='banner';b.textContent='⏳ Warming up sensors (10 s average)...';}
 else if(d.moisture!=null&&d.moisture<th){b.className='banner bad';b.textContent=`🥵 Your girls are thirsty! Soil at ${d.moisture}% – time to water 💧`;}
 else if(!d.dhtOk){b.className='banner warn';b.textContent='⚠️ Climate sensor ('+(s.climate||'DHT22')+') not responding – check the wiring';}
 else if(d.temp>31||d.temp<15){b.className='banner warn';b.textContent=d.temp>31?'🔥 It is hot in the tent – check the ventilation':'🥶 It is cold in the tent';}
 else{b.className='banner';b.textContent='🌿 All good – plants are happy & hydrated. Stay green!';}
}

function setConn(ok){$('connDot').className='dot '+(ok?'on':'off');$('conn').textContent=ok?'live':'offline';}
async function load(){
 try{const r=await fetch('/data'),first=!D;D=await r.json();render();if(first&&H.length)chart();setConn(true);}
 catch(e){setConn(false);}
}
async function loadHist(){try{H=await (await fetch('/history?hours='+HR)).json();chart();if(D)render();}catch(e){}}
function setRange(h){HR=h;try{localStorage.setItem('ggRange',h);}catch(e){}
 document.querySelectorAll('#range button').forEach(b=>b.classList.toggle('on',+b.dataset.h===h));loadHist();}
document.querySelectorAll('#range button').forEach(b=>{b.onclick=()=>setRange(+b.dataset.h);b.classList.toggle('on',+b.dataset.h===HR);});

let HX=null;   // pointer position over the chart (CSS px), null = none
function chart(){
 const cv=$('chart'),dpr=devicePixelRatio||1,W=cv.clientWidth,Ht=cv.clientHeight;
 cv.width=W*dpr;cv.height=Ht*dpr;const g=cv.getContext('2d');g.scale(dpr,dpr);
 const pl=34,pr=10,pt=10,pb=24,w=W-pl-pr,h=Ht-pt-pb;
 g.clearRect(0,0,W,Ht);g.font='11px system-ui';g.fillStyle='#8fae94';g.strokeStyle='#ffffff12';
 for(let v=0;v<=100;v+=20){const y=pt+h-h*v/100;g.beginPath();g.moveTo(pl,y);g.lineTo(pl+w,y);g.stroke();g.fillText(v,6,y+4);}
 if(H.length<2){g.fillText('Collecting data... (one point every 5 minutes)',pl+10,pt+h/2);return;}
 const t0=H[0][0],t1=H[H.length-1][0],useT=t0>0&&t1>t0;
 const X=(p,i)=>pl+(useT?(p[0]-t0)/(t1-t0):i/(H.length-1))*w,Y=v=>pt+h-h*Math.max(0,Math.min(100,v))/100;
 if(useT){g.save();g.setLineDash([2,4]);g.strokeStyle='#ffffff2a';g.fillStyle='#8fae94';      // midnight
  for(const dd=new Date(t0*1000);;){dd.setHours(24,0,0,0);const mm=dd.getTime()/1000;if(mm>=t1)break;const x=pl+(mm-t0)/(t1-t0)*w;
   g.beginPath();g.moveTo(x,pt);g.lineTo(x,pt+h);g.stroke();
   const s=dd.toLocaleDateString([],{weekday:'short',day:'2-digit',month:'2-digit'});g.fillText(s,Math.min(x+5,pl+w-g.measureText(s).width),pt+12);}
  g.restore();}
 if(useT){g.fillStyle='#8fae94';for(let k=0;k<=4;k++){const t=t0+(t1-t0)*k/4,x=pl+w*k/4;const s=new Date(t*1000).toLocaleString([],t1-t0>86400?{weekday:'short',hour:'2-digit',minute:'2-digit'}:{hour:'2-digit',minute:'2-digit'});const tw=g.measureText(s).width;g.fillText(s,Math.max(pl,Math.min(x-tw/2,W-tw-2)),Ht-6);}}
 if(D){g.strokeStyle='#ff6b5b';g.setLineDash([5,5]);g.beginPath();g.moveTo(pl,Y(D.threshold));g.lineTo(pl+w,Y(D.threshold));g.stroke();g.setLineDash([]);}
 const gr=g.createLinearGradient(0,pt,0,pt+h);gr.addColorStop(0,'#5fd06850');gr.addColorStop(1,'#5fd06800');   // soil area
 g.fillStyle=gr;g.beginPath();let last=null;
 H.forEach((p,i)=>{if(p[1]==null){if(last!=null){g.lineTo(last,pt+h);g.closePath();}last=null;return;}
  const x=X(p,i),y=Y(p[1]);if(last==null){g.moveTo(x,pt+h);g.lineTo(x,y);}else g.lineTo(x,y);last=x;});
 if(last!=null){g.lineTo(last,pt+h);g.closePath();}
 g.fill();
 g.lineJoin='round';g.lineCap='round';
 [[1,'#5fd068'],[2,'#f5c542'],[3,'#58b8ff']].forEach(([k,c])=>{
  g.strokeStyle=c;g.lineWidth=2.2;g.beginPath();let on=false;
  H.forEach((p,i)=>{if(p[k]==null){on=false;return;}const x=X(p,i),y=Y(p[k]);on?g.lineTo(x,y):g.moveTo(x,y);on=true;});
  g.stroke();
 });
 if(H.length){const p=H[H.length-1];if(p[1]!=null){g.save();g.shadowColor='#5fd068';g.shadowBlur=10;g.fillStyle='#5fd068';g.beginPath();g.arc(X(p,H.length-1),Y(p[1]),4,0,7);g.fill();g.restore();}}
 if(HX!=null&&HX>=pl&&HX<=pl+w){                                                          // values at the pointer
  let bi=0,bd=1e9;H.forEach((p,i)=>{const dd=Math.abs(X(p,i)-HX);if(dd<bd){bd=dd;bi=i;}});
  const p=H[bi],x=X(p,bi);
  g.strokeStyle='#ffffff55';g.lineWidth=1;g.beginPath();g.moveTo(x,pt);g.lineTo(x,pt+h);g.stroke();
  [[1,'#5fd068'],[2,'#f5c542'],[3,'#58b8ff']].forEach(([k,c])=>{if(p[k]!=null){g.fillStyle=c;g.beginPath();g.arc(x,Y(p[k]),3.5,0,7);g.fill();}});
  const L=[p[0]?new Date(p[0]*1000).toLocaleString([],{weekday:'short',hour:'2-digit',minute:'2-digit'}):'',
   '💧 '+(p[1]??'--')+' %','🌡️ '+(p[2]!=null?p[2].toFixed(1):'--')+' °C','💨 '+(p[3]!=null?p[3].toFixed(1):'--')+' %'];
  g.font='12px system-ui';const bw=Math.max(...L.map(l=>g.measureText(l).width))+18,bh=L.length*17+10;
  let bx=x+12;if(bx+bw>pl+w)bx=x-12-bw;const by=pt+18;
  g.fillStyle='#0b140de8';g.strokeStyle='#24402a';g.beginPath();g.roundRect?g.roundRect(bx,by,bw,bh,9):g.rect(bx,by,bw,bh);g.fill();g.stroke();
  g.fillStyle='#e6f2e7';L.forEach((l,i)=>g.fillText(l,bx+9,by+19+i*17));
 }
}
{const cv=$('chart'),hov=e=>{const r=cv.getBoundingClientRect(),q=e.touches?e.touches[0]:e;HX=q.clientX-r.left;chart();};
 cv.addEventListener('mousemove',hov);cv.addEventListener('touchstart',hov,{passive:true});cv.addEventListener('touchmove',hov,{passive:true});
 cv.addEventListener('mouseleave',()=>{HX=null;chart();});cv.addEventListener('touchend',()=>setTimeout(()=>{HX=null;chart();},4000));}

// --- tent camera: the picture comes straight from the camera ESP32 ---
let camNext=0,camFail=false;
const camUrl=p=>'http://'+D.cam.ip+p;
function camLoad(fresh){
 if(!D||!D.cam||!D.cam.ip)return;
 camFail=false;camNext=Date.now()+(D.cam.refresh||600)*1000;
 $('camImg').src=camUrl('/snapshot.jpg?'+(fresh?'fresh=1&':'')+'t='+Date.now());
 if(fresh)toast('📷 Taking a new picture...');
}
// dark picture = grow light off: say so instead of showing a black square
function camLoaded(){
 const im=$('camImg');$('camEmpty').style.display='none';
 try{const c=document.createElement('canvas');c.width=32;c.height=24;const g=c.getContext('2d');g.drawImage(im,0,0,32,24);
  const px=g.getImageData(0,0,32,24).data;let s=0;for(let i=0;i<px.length;i+=4)s+=px[i]+px[i+1]+px[i+2];
  $('camDark').classList.toggle('show',s/(px.length/4*3)<18);}catch(e){}
}
function camZoom(on){const b=$('camBig');if(on){if(!$('camImg').src)return;b.firstChild.src=$('camImg').src;}b.classList.toggle('show',on);}
function camErr(){camFail=true;$('camImg').removeAttribute('src');$('camEmpty').style.display='';$('camDark').classList.remove('show');camNext=Date.now()+30000;}
function camSend(){if(D&&D.cam&&D.cam.ip)post(camUrl('/api/telegram-photo'));}
function camOpen(p){if(D&&D.cam&&D.cam.ip)open(camUrl(p));}
function camRender(){
 const c=D.cam;if(!c||!c.ip)return;
 $('camCard').style.display='';
 $('camState').innerHTML=c.online?'<span class="dot '+(c.sensorOk?'on':'off')+'"></span>'+(c.sensorOk?'online':'camera sensor not found')+(c.sd?' · SD ✅':' · no SD card'):'<span class="dot off"></span>offline';
 const tag=$('camTag');
 if(camFail){tag.style.display='';tag.textContent='⚠️ camera not reachable from this device';}
 else if(c.bytes){tag.style.display='';tag.textContent=(c.shot?new Date(c.shot*1000).toLocaleString([],{day:'2-digit',month:'2-digit',hour:'2-digit',minute:'2-digit'})+' · ':'')+c.w+'×'+c.h+' · '+Math.round(c.bytes/1024)+' kB';}
 $('camTg').textContent=c.photoHour==null?'--':(c.photoHour<0?'daily photo off':'daily at '+c.photoHour+':00')+' · last sent: '+(c.lastTg?new Date(c.lastTg*1000).toLocaleString():'--')+(c.tgQueue?' · '+c.tgQueue+' queued':'');
 if(c.online&&Date.now()>=camNext)camLoad(false);
}

async function loadEv(){try{const E=await (await fetch('/events')).json();
 $('ev').innerHTML=E.length?E.slice(0,30).map(e=>'<div><span>'+(e.t?new Date(e.t*1000).toLocaleString([],{day:'2-digit',month:'2-digit',hour:'2-digit',minute:'2-digit'}):'+'+e.up+' s')+'</span><span>'+esc(e.text)+'</span></div>').join(''):'no events';}catch(e){}}

function toast(m){const t=$('toast');t.textContent=m;t.classList.add('show');clearTimeout(t._h);t._h=setTimeout(()=>t.classList.remove('show'),3400);}
async function post(url,confirmMsg){
 if(confirmMsg&&!confirm(confirmMsg))return;
 try{const r=await fetch(url,{method:'POST'});const j=await r.json();toast((j.ok?'✅ ':'⚠️ ')+j.msg);load();loadEv();}
 catch(e){toast('⚠️ Request failed');}
}
function saveSettings(){post(`/api/settings?threshold=${$('thr').value}&reportHour=${$('rep').value}`);}

load();loadHist();loadEv();setInterval(load,2000);setInterval(loadHist,60000);setInterval(loadEv,20000);addEventListener('resize',chart);
</script>
</body>
</html>)rawliteral";
