/*! Bezel bridge 0.1.0 | Apache-2.0 | paretocybernetics.com */
(function(w){'use strict';
if(w.bezel)return;
var n=Math.floor(Math.random()*1e9)*1000,p={},l={},F=Object.freeze,f=w.fetch,Q,N=0;
function send(s){var h=w.webkit&&w.webkit.messageHandlers&&w.webkit.messageHandlers.bezel,c=w.chrome&&w.chrome.webview;
if(h)h.postMessage(s);else if(c)c.postMessage(s);else throw new Error('bezel: native bridge unavailable')}
function invoke(cmd,payload){return new Promise(function(res,rej){var id=++n;p[id]=[res,rej];
try{send(JSON.stringify({id:id,cmd:String(cmd),payload:payload===undefined?null:payload}))}catch(e){delete p[id];rej(e)}})}
function on(ev,fn){(l[ev]=l[ev]||[]).push(fn);return function(){var a=l[ev]||[],i=a.indexOf(fn);if(i>=0)a.splice(i,1)}}
function fire(ev,d){(l[ev]||[]).slice().forEach(function(x){try{x(d)}catch(e){console.error(e)}})}
function later(v,ev){N++;Q=Promise.all([Q,v]).then(function(a){fire(ev,a[1])}).catch(console.error).then(function(){if(!--N)Q=0})}
Object.defineProperty(w,'__bezel',{value:F({
_r:function(id,ok,v){var q=p[id];if(q){delete p[id];ok&1?q[0](ok>1?v():v):q[1](ok?v:new Error(v))}return!!q},
_f:function(u,b){return f.call(w,u).then(function(r){if(!r.ok)throw 0;return b?r.arrayBuffer():r.json()}).catch(function(){return invoke('bezel.large',u)})},
_e:function(ev,d){N?later(d,ev):fire(ev,d)},
_b:function(ev,v){var a=l[ev];if(!a||!a.length)return false;later(v(),ev);return true}})});
Object.defineProperty(w,'bezel',{value:F({version:'0.1.0',invoke:invoke,on:on,
window:F({label:w.__bezelWindow||'main',setTitle:function(t){return invoke('bezel.window.setTitle',{title:String(t)})}}),
clipboard:F({read:function(){return invoke('bezel.clipboard.read')},
write:function(t){return invoke('bezel.clipboard.write',{text:String(t)})}}),
dialog:F({openFile:function(o){return invoke('bezel.dialog.openFile',o||{})},
saveFile:function(o){return invoke('bezel.dialog.saveFile',o||{})}})})});
})(window);
