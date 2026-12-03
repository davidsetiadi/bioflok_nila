#pragma once
#include <Arduino.h>

// Halaman dashboard (disajikan ESP32 di http://<ip>/ atau http://bioflok.local/)
// Mandiri: tanpa CDN, tetap jalan walau WiFi tidak punya internet.
const char DASHBOARD_HTML[] PROGMEM = R"rawliteral(<!DOCTYPE html>
<html lang="id"><head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Kolam Bioflok</title>
<style>
:root{--bg:#f3f6f4;--card:#fff;--tx:#17251f;--mu:#6b7a73;--ok:#138a5e;--wr:#c27c0e;--bad:#c0392b;--ln:#e3e9e6}
@media(prefers-color-scheme:dark){:root{--bg:#0f1714;--card:#17221e;--tx:#e6efeb;--mu:#93a39c;--ln:#24332d}}
*{box-sizing:border-box}body{margin:0;font-family:system-ui,sans-serif;background:var(--bg);color:var(--tx)}
header{padding:18px 20px 6px;display:flex;justify-content:space-between;align-items:baseline;flex-wrap:wrap;gap:6px}
h1{font-size:20px;margin:0;font-weight:600}#st{font-size:13px;color:var(--mu)}
.dot{display:inline-block;width:8px;height:8px;border-radius:50%;background:var(--bad);margin-right:6px}
.dot.on{background:var(--ok)}
main{display:grid;grid-template-columns:repeat(auto-fill,minmax(220px,1fr));gap:14px;padding:14px 20px 24px}
.c{background:var(--card);border:1px solid var(--ln);border-radius:14px;padding:14px 16px}
.l{font-size:13px;color:var(--mu)}.v{font-size:32px;font-weight:600;margin:4px 0 2px}.u{font-size:15px;color:var(--mu);font-weight:400}
.s{font-size:12px;font-weight:600}.s.ok{color:var(--ok)}.s.wr{color:var(--wr)}.s.bad{color:var(--bad)}
canvas{width:100%;height:56px;margin-top:8px;display:block}
footer{padding:0 20px 20px;font-size:12px;color:var(--mu)}
</style></head><body>
<header><h1>Kolam Bioflok Nila</h1><div id="st"><span class="dot" id="dot"></span><span id="stt">Menghubungkan...</span></div></header>
<main id="g"></main>
<footer>Grafik: 10 menit terakhir (sampel tiap 5 detik). Perangkat: <span id="ip"></span> &middot; FW <span id="fw"></span></footer>
<script>
const M=[
 {k:'ph',n:'pH',u:'',d:2,c:'#138a5e',st:v=>v<6.5||v>8.5?['bad','Di luar batas']:v<7||v>8?['wr','Waspada']:['ok','Ideal']},
 {k:'suhu',n:'Suhu air',u:'°C',d:1,c:'#d35400',st:v=>v<25||v>32?['bad','Di luar batas']:v<27||v>30?['wr','Waspada']:['ok','Ideal']},
 {k:'tds',n:'TDS',u:'ppm',d:0,c:'#2e86c1',st:null},
 {k:'ntu',n:'Kekeruhan',u:'NTU',d:0,c:'#8e6e3b',st:v=>v>=3000?['wr','Batas atas sensor']:null},
 {k:'air',n:'Tinggi air',u:'cm',d:1,c:'#1f6f8b',st:null},
 {k:'jarak',n:'Jarak sensor',u:'cm',d:1,c:'#7d5ba6',st:null},
 {k:'ec',n:'EC',u:'µS/cm',d:0,c:'#5d6d7e',st:null}];
const g=document.getElementById('g');
M.forEach(m=>{g.insertAdjacentHTML('beforeend',`<div class="c"><div class="l">${m.n}</div><div class="v"><span id="v_${m.k}">--</span> <span class="u">${m.u}</span></div><div class="s" id="s_${m.k}">&nbsp;</div><canvas id="c_${m.k}"></canvas></div>`)});
function draw(m,arr){const cv=document.getElementById('c_'+m.k),r=devicePixelRatio||1,w=cv.clientWidth,h=56;cv.width=w*r;cv.height=h*r;const x=cv.getContext('2d');x.scale(r,r);
 const p=arr.map((v,i)=>[i,v]).filter(a=>a[1]!==null);if(p.length<2)return;let lo=Math.min(...p.map(a=>a[1])),hi=Math.max(...p.map(a=>a[1]));if(hi-lo<1e-6){hi+=1;lo-=1}
 const X=i=>i/(arr.length-1)*(w-4)+2,Y=v=>h-4-(v-lo)/(hi-lo)*(h-8);x.strokeStyle=m.c;x.lineWidth=1.8;x.beginPath();p.forEach((a,j)=>j?x.lineTo(X(a[0]),Y(a[1])):x.moveTo(X(a[0]),Y(a[1])));x.stroke();
 x.fillStyle=getComputedStyle(document.body).getPropertyValue('--mu');x.font='10px system-ui';x.fillText(hi.toFixed(m.d),2,10);x.fillText(lo.toFixed(m.d),2,h-2)}
async function live(){try{const d=await (await fetch('/api/data')).json();
 M.forEach(m=>{const v=d[m.k],e=document.getElementById('v_'+m.k),s=document.getElementById('s_'+m.k);e.textContent=v===null?'--':v.toFixed(m.d);
  let r=v!==null&&m.st?m.st(v):null;s.className='s '+(r?r[0]:'');s.innerHTML=v===null?'Sensor tidak terbaca':(r?r[1]:'&nbsp;')});
 document.getElementById('dot').className='dot on';document.getElementById('stt').textContent='Live · '+new Date().toLocaleTimeString('id-ID');
 document.getElementById('ip').textContent=d.ip;document.getElementById('fw').textContent=d.fw;
}catch(e){document.getElementById('dot').className='dot';document.getElementById('stt').textContent='Terputus, mencoba lagi...'}}
async function hist(){try{const h=await (await fetch('/api/history')).json();M.forEach(m=>draw(m,h[m.k]||[]))}catch(e){}}
live();hist();setInterval(live,2000);setInterval(hist,10000);addEventListener('resize',hist);
</script></body></html>)rawliteral";
