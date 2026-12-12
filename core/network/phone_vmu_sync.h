// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
namespace phone_vmu {
inline constexpr char cardSync[] = R"VMUSYNC(
'use strict';
// Each checkpoint has an idempotency token. A lost HTTP reply must never mark
// unsaved bytes as saved, or replay an old card over newer progress.
class PhoneVmuSync {
 constructor(core,report,storage,key){
  this.core=core;this.report=report;this.storage=storage;this.key=key;
  this.owner=null;this.pending=null;this.saved=null;this.inFlight=null;this.resolution=null;this.returning=false;this.returned=false;this.blocked=false;
  this.needsRecoveryLease=false;this.baseOperation=null;
 }
 static token(){return Array.from(crypto.getRandomValues(new Uint8Array(16)),b=>b.toString(16).padStart(2,'0')).join('');}
 static equal(a,b){
  if(a.length!==b.length)return false;
  // Flash and its snapshots are aligned 128 KiB byte arrays.
  if(((a.byteOffset|b.byteOffset|a.length)&3)===0){
   a=new Uint32Array(a.buffer,a.byteOffset,a.length/4);
   b=new Uint32Array(b.buffer,b.byteOffset,b.length/4);
  }
  for(let i=0;i<a.length;++i)if(a[i]!==b[i])return false;
  return true;
 }
 // Version 1: sorted runs of up to 256 changed bytes. Each starts with a
 // 24-bit little-endian offset and length minus one. Fall back on dense data.
 static changes(data,base,limit){
  if(((data.byteOffset|data.length|base?.byteOffset)&3)!==0)return null;
  const patch=[1];
  const words=new Uint32Array(data.buffer,data.byteOffset,data.length/4);
  const previous=base&&new Uint32Array(base.buffer,base.byteOffset,base.length/4);
  for(let i=0;i<data.length;){
   if((i&3)===0){
    let j=i>>2;
    while(j<words.length&&words[j]===(previous?previous[j]:0))++j;
    i=j*4;
    if(i===data.length)break;
   }
   if(data[i]===(base?base[i]:0)){++i;continue;}
   const start=i++;
   while(i<data.length&&i-start<256&&data[i]!==(base?base[i]:0))++i;
   if(patch.length+4+i-start>limit)return null;
   patch.push(start&255,(start>>8)&255,start>>16,i-start-1);
   for(let j=start;j<i;++j)patch.push(data[j]);
  }
  return new Uint8Array(patch);
 }
 static base64(bytes){
  if(bytes.toBase64)return bytes.toBase64();
  let text='';
  for(let i=0;i<bytes.length;i+=8192)text+=String.fromCharCode(...bytes.subarray(i,i+8192));
  return btoa(text);
 }
 static encode(bytes){
  // Recovery is independent of the server and of any other storage key.
  const sparse=PhoneVmuSync.changes(bytes,null,16384);
  return sparse?'s1:'+PhoneVmuSync.base64(sparse):PhoneVmuSync.base64(bytes);
 }
 static decode(text){
  const sparse=text.startsWith('s1:');
  const binary=atob(sparse?text.slice(3):text);
  const data=new Uint8Array(binary.length);
  for(let i=0;i<data.length;++i)data[i]=binary.charCodeAt(i);
  if(!sparse)return data; // Includes recovery records saved by older builds.
  if(data[0]!==1||data.length>16384)throw new Error('Invalid VMU recovery data');
  const result=new Uint8Array(131072);
  let end=0;
  for(let i=1;i<data.length;){
   if(data.length-i<4)throw new Error('Truncated VMU recovery range');
   const offset=data[i]|(data[i+1]<<8)|(data[i+2]<<16),size=data[i+3]+1;
   i+=4;
   if(offset<end||offset+size>result.length||size>data.length-i)throw new Error('Invalid VMU recovery range');
   result.set(data.subarray(i,i+size),offset);
   i+=size;end=offset+size;
  }
  return result;
 }
 remember(){
  if(!this.owner)return;
  try{
   this.storage?.setItem(this.key,JSON.stringify({savedAt:Date.now(),owner:this.owner,card:PhoneVmuSync.encode(this.core.flash),
    pending:this.pending?{...this.pending,data:PhoneVmuSync.equal(this.pending.data,this.core.flash)?'=':PhoneVmuSync.encode(this.pending.data)}:null}));
  }catch(_){this.report('Browser storage unavailable. Keep this tab open until progress is synced.');}
 }
 restore(){
  try{
   const saved=JSON.parse(this.storage?.getItem(this.key)||'null');if(!saved)return null;
   const bytes=PhoneVmuSync.decode(saved.card);
   if(bytes.length!==131072||!saved.owner||!/^[0-7]$/.test(saved.owner.slot)||!/^[0-9a-f]{32}$/.test(saved.owner.lease)||typeof saved.owner.revision!=='string'||!Number.isSafeInteger(saved.owner.sequence)||saved.owner.sequence<0)return null;
   if(saved.owner.previousLease!==undefined&&(!/^[0-9a-f]{32}$/.test(saved.owner.previousLease)||saved.owner.previousLease===saved.owner.lease||saved.owner.ready))return null;
   if(saved.pending){
    const data=saved.pending.data==='='?bytes.slice():PhoneVmuSync.decode(saved.pending.data);
    if(data.length!==131072||!/^[0-9a-f]{32}$/.test(saved.pending.operation))return null;
    this.pending={...saved.pending,data};
    this.returning=!!this.pending.returning;
   }
   this.owner=saved.owner;this.needsRecoveryLease=true;this.baseOperation=null;this.saved=null;return bytes;
  }catch(_){return null;}
 }
 async request(path,options={}){
  const controller=new AbortController(),timeout=setTimeout(()=>controller.abort(),5000);
  try{return await fetch(path,{...options,cache:'no-store',signal:controller.signal});}
  finally{clearTimeout(timeout);}
 }
 async checkout(slot,revision,lease){
  this.owner={slot,revision,lease,ready:false,sequence:0};this.saved=null;this.pending=null;this.returned=false;this.blocked=false;this.needsRecoveryLease=false;this.baseOperation=null;this.remember();
  try{await this.claim();}catch(error){
   if(error.conflict){this.owner=null;try{this.storage?.removeItem(this.key);}catch(_){}this.report('Automatic sync unavailable. Download this local copy to keep its progress.');}
   throw error;
  }
  this.report('Progress sync is on. The VMU is unplugged from the Dreamcast while you play.');
 }
 // Conflict resolution chosen by the user: keep this phone's card and take
 // ownership even though the desktop revision moved on.
 async forceTakeover(){
  if(!this.owner)throw new Error('No phone session to keep.');
  if(this.resolution)throw new Error('A VMU conflict action is already in progress.');
  const previous=this.inFlight;
  const operation=(async()=>{
   if(previous)await previous;
   if(!this.owner)throw new Error('No phone session to keep.');
   if(this.needsRecoveryLease||this.owner.previousLease){
    try{await this.ensureLease();}
    catch(error){
     if(error.status!==409)throw error;
     // An explicit forced checkout with a fresh token can claim a free
     // card after sharing restarts. It cannot replace another phone.
     this.needsRecoveryLease=false;
     delete this.owner.previousLease;
     this.owner.lease=PhoneVmuSync.token();
    }
   }
   this.blocked=false;this.returning=false;this.owner.ready=false;
   this.pending=null;this.saved=null;this.remember();
   await this.claim(true);
   this.pending={operation:(++this.owner.sequence).toString(16).padStart(32,'0'),data:new Uint8Array(this.core.flash),returning:false};
   this.remember();
   await this.sendPending();
   return true;
  })();
  this.resolution=operation;
  try{return await operation;}
  catch(error){
   if(error.conflict)this.blocked=true;
   this.report(error.conflict?'The desktop card is still in use. Your phone copy is preserved; retry when it is available.':
    error.disk?'Hollycast could not save the VMU. Your phone copy is preserved; retry keeping it.':
    'The phone copy is preserved, but Hollycast has not confirmed the save. Retry keeping it.');
   throw error;
  }
  finally{this.resolution=null;this.returning=!!this.pending?.returning;}
 }
 // Conflict resolution: drop the phone copy so the caller can reload the card.
 async discard(){
  if(this.resolution)throw new Error('A VMU conflict action is already in progress.');
  const previous=this.inFlight;
  const operation=(async()=>{
   if(previous)await previous;
   const owner=this.owner;
   if(owner){
    let lease;
    try{
     if(this.needsRecoveryLease||owner.previousLease)await this.ensureLease();
     lease=owner.lease;
    }catch(error){
     if(error.status!==409)throw error;
     // A fresh token can acknowledge an already-free slot without releasing another tab's card.
     lease=PhoneVmuSync.token();
    }
    const response=await this.request('release/'+owner.slot,{method:'POST',headers:{'Content-Type':'application/octet-stream','X-VMU-Lease':lease},body:new Uint8Array([0])});
    if(!response.ok&&response.status!==403&&response.status!==404){
     const error=new Error(response.status===409?'This VMU is now in use by another phone. Your phone copy is preserved.':'Hollycast could not reconnect the VMU. Your phone copy is preserved.');
     error.conflict=response.status===409;throw error;
    }
   }
   this.owner=null;this.pending=null;this.saved=null;this.blocked=false;this.returning=false;this.returned=false;this.needsRecoveryLease=false;
   try{this.storage?.removeItem(this.key);}catch(_){}
   return true;
  })();
  this.resolution=operation;
  try{return await operation;}
  catch(error){if(error.conflict)this.blocked=true;throw error;}
  finally{this.resolution=null;}
 }
 async claim(force=false){
  const {slot,revision,lease,previousLease}=this.owner;
  const headers={'Content-Type':'application/octet-stream','If-Match':revision,'X-VMU-Lease':lease};
  if(previousLease)headers['X-VMU-Previous-Lease']=previousLease;
  if(force)headers['X-VMU-Force']='1';
  const response=await this.request('checkout/'+slot,{method:'POST',headers,body:new Uint8Array([0])});
  if(!response.ok){const error=new Error(response.status===409?'This VMU changed or is already in use. Try again after the Dreamcast finishes saving. If its phone session was lost, turn Connect Phone off and on in Hollycast, then reload the saved pairing page.':'This VMU cannot sync. Use a writable card outside netplay.');error.status=response.status;error.conflict=response.status===403||response.status===409;throw error;}
  delete this.owner.previousLease;this.owner.ready=true;this.remember();
 }
 async ensureLease(){
  // Finish a saved checkout or rotation before establishing this page's
  // identity. Persist the pair before sending so losing the reply is safe.
  if(!this.owner.ready)await this.claim();
  if(!this.needsRecoveryLease)return;
  this.needsRecoveryLease=false;
  this.owner.previousLease=this.owner.lease;
  this.owner.lease=PhoneVmuSync.token();
  this.owner.ready=false;
  this.remember();
  await this.claim();
 }
 checkpoint(returning=false){
  if(this.resolution)return returning?this.resolution.then(ok=>ok?this.checkpoint(true):false):this.resolution;
  if(!this.owner)return Promise.resolve(true);
  if(this.inFlight)return returning?this.inFlight.then(ok=>ok?this.checkpoint(true):false):this.inFlight;
  if(this.blocked)return Promise.resolve(false);
  this.returning=returning||!!this.pending?.returning;
  this.inFlight=this.transfer(returning).finally(()=>{this.inFlight=null;this.returning=!!this.pending?.returning;});
  return this.inFlight;
 }
 async transfer(returning){
  try{
   if(!this.owner.ready||this.needsRecoveryLease)await this.ensureLease();
   // Finish the previous operation before creating another. Its result may
   // have reached disk even when the phone lost the response or reloaded.
   if(this.pending){this.remember();await this.sendPending();}
   if(!this.owner)return true;
   if(!returning&&this.saved&&PhoneVmuSync.equal(this.core.flash,this.saved))return true;
   const data=new Uint8Array(this.core.flash);
   this.pending={operation:(++this.owner.sequence).toString(16).padStart(32,'0'),data,returning};this.remember();
   await this.sendPending(true);return true;
  }catch(error){
   if(error.conflict)this.blocked=true;
   this.report(error.conflict?'Sync stopped because the desktop card changed or sharing ended. Your phone copy is preserved; download it to keep it.':
    error.disk?'Hollycast could not save the VMU. Your phone copy is preserved. Check disk access, then retry returning.':
    'Progress is waiting to sync. Keep Hollycast running and resume the Dreamcast if paused. Retrying automatically.');
   return false;
  }
 }
 async sendPending(allowDelta=false){
  const operation=this.pending,owner=this.owner;
  const headers={'Content-Type':'application/octet-stream','X-VMU-Lease':owner.lease,'X-VMU-Operation':operation.operation,'X-VMU-Return':operation.returning?'1':'0'};
  // Only the previous confirmed operation is a valid base. Retries, reloads,
  // force takeovers and older desktops always receive a full snapshot.
  const patch=allowDelta&&this.saved&&this.baseOperation&&PhoneVmuSync.changes(operation.data,this.saved,16384);
  const postHeaders=patch?{...headers,'X-VMU-Base':this.baseOperation}:headers;
  this.baseOperation=null; // A failed write retires the desktop's previous operation too.
  let response=await this.request('sync/'+owner.slot,{method:'POST',headers:postHeaders,body:patch||operation.data});
  for(let attempt=0;response.status===202&&attempt<20;++attempt){
   await new Promise(resolve=>setTimeout(resolve,100));
   response=await this.request('sync/'+owner.slot,{headers});
  }
  if(response.status!==200){
   const error=new Error('Sync pending');error.conflict=response.status===409||response.status===403||response.status===404;error.disk=response.status===500;
   // A failed disk write is acknowledged as failed, so retry with a fresh
   // operation while retaining the phone's complete current card.
    if(error.disk){this.pending=null;this.remember();}
   throw error;
  }
  this.baseOperation=response.headers?.get('X-VMU-Delta')==='1'?operation.operation:null;
  this.saved=operation.data;this.pending=null;
  if(operation.returning){
   this.owner=null;this.saved=null;this.returned=true;
   try{this.storage?.removeItem(this.key);}catch(_){}
   this.report('Progress saved to Hollycast. VMU reconnected.');
  }else{
   this.remember();this.report('Progress saved to Hollycast. Choose Return to Dreamcast when you finish.');
  }
 }
}
)VMUSYNC";
}
