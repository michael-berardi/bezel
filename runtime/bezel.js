/*! Bezel bridge 0.1.0 | Apache-2.0 | paretocybernetics.com */
(function(w){'use strict';
if(w.bezel)return;
var n=0,p={},l={},F=Object.freeze;
function send(s){var h=w.webkit&&w.webkit.messageHandlers&&w.webkit.messageHandlers.bezel,c=w.chrome&&w.chrome.webview;
if(h)h.postMessage(s);else if(c)c.postMessage(s);else throw new Error('bezel: native bridge unavailable')}
function invoke(cmd,payload){return new Promise(function(res,rej){var id=++n;p[id]=[res,rej];
try{send(JSON.stringify({id:id,cmd:String(cmd),payload:payload===undefined?null:payload}))}catch(e){delete p[id];rej(e)}})}
function on(ev,fn){(l[ev]=l[ev]||[]).push(fn);return function(){var a=l[ev]||[],i=a.indexOf(fn);if(i>=0)a.splice(i,1)}}
Object.defineProperty(w,'__bezel',{value:F({
_r:function(id,ok,v){var q=p[id];if(q){delete p[id];ok?q[0](v):q[1](new Error(v))}},
_e:function(ev,d){(l[ev]||[]).slice().forEach(function(f){try{f(d)}catch(e){console.error(e)}})}})});
Object.defineProperty(w,'bezel',{value:F({version:'0.1.0',invoke:invoke,on:on,
window:F({setTitle:function(t){return invoke('bezel.window.setTitle',{title:String(t)})}}),
clipboard:F({read:function(){return invoke('bezel.clipboard.read')},
write:function(t){return invoke('bezel.clipboard.write',{text:String(t)})}}),
dialog:F({openFile:function(o){return invoke('bezel.dialog.openFile',o||{})},
saveFile:function(o){return invoke('bezel.dialog.saveFile',o||{})}})})});
})(window);
