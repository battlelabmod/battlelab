// The join page's script (src/index.js joinPage). Opens the game once on load (the browser asks the player first),
// Copy puts the code on the clipboard. A browser that doesn't know battlelab:// (Battle Lab not installed, or older
// than this feature) does nothing at all, so when the page keeps focus for 2.5 s after a try, the "didn't open" help
// is shown.
(function(){var a=document.getElementById("open");if(!a)return;
var h=document.getElementById("help"),left=false,t;
window.addEventListener("blur",function(){left=true});
document.addEventListener("visibilitychange",function(){if(document.hidden)left=true});
function tryOpen(){left=false;clearTimeout(t);location.href=a.href;t=setTimeout(function(){if(!left)h.hidden=false},2500)}
a.addEventListener("click",function(e){e.preventDefault();tryOpen()});
setTimeout(tryOpen,300);
var b=document.getElementById("copy"),s=document.getElementById("copied");
b.addEventListener("click",function(){navigator.clipboard.writeText(a.getAttribute("data-code")).then(function(){s.textContent=s.dataset.ok},function(){s.textContent=s.dataset.fail})});})();
