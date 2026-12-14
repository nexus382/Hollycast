// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
namespace phone_vmu {
inline constexpr char displaySettings[] = R"VMUDISPLAY(
'use strict';
function setupDisplay(){
 const key='hollycast-vmu-display';
 let saved={};
 try{saved=JSON.parse(storeGet(key))||{};}catch(_){}
 const choices={shell:['white','smoke','blue','lavender'],style:['classic','modern'],layout:['auto','portrait','landscape']};
 const prefs={};
 function apply(){
  for(const name of Object.keys(choices))document.body.setAttribute('data-'+name,prefs[name]);
  for(const name of ['contrast','brightness'])document.body.style.setProperty('--lcd-'+name,prefs[name]/100);
  document.body.classList.toggle('lcd-grid',prefs.grid);
  document.body.classList.toggle('lcd-only',prefs.only);
  lcd.classList.toggle('rotated',prefs.rotated);
  $('layout').textContent=prefs.only?'Show buttons':'LCD only';
  $('rotate').setAttribute('aria-pressed',String(prefs.rotated));
 }
 function save(){apply();storeSet(key,JSON.stringify(prefs));keepControlsOpen();}
 for(const [name,options] of Object.entries(choices)){
  const select=$('display-'+name);
  select.value=prefs[name]=options.includes(saved[name])?saved[name]:options[0];
  select.addEventListener('change',()=>{prefs[name]=select.value;save();});
 }
 for(const name of ['contrast','brightness']){
  const slider=$('display-'+name);
  slider.value=prefs[name]=Number.isInteger(saved[name])&&saved[name]>=60&&saved[name]<=160?saved[name]:100;
  slider.addEventListener('input',()=>{prefs[name]=Number(slider.value);apply();keepControlsOpen();});
  slider.addEventListener('change',save);
 }
 for(const name of ['grid','haptics']){
  const box=$('display-'+name);
  box.checked=prefs[name]=saved[name]===true;
  box.addEventListener('change',()=>{prefs[name]=box.checked;save();});
 }
 $('haptics-label').hidden=typeof navigator.vibrate!=='function';
 prefs.only=saved.only===true;
 prefs.rotated=saved.rotated===true;
 $('layout').addEventListener('click',()=>{prefs.only=!prefs.only;save();});
 $('rotate').addEventListener('click',()=>{prefs.rotated=!prefs.rotated;save();});
 apply();
 return prefs;
}
)VMUDISPLAY";
}
