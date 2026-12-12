// Tests package identity, SHA-256 and the browser installer's no-file state.
import assert from 'node:assert/strict';
import { webcrypto } from 'node:crypto';
import { readFileSync } from 'node:fs';
import { verifyPackage } from '../site/verify.js';
import { readReleaseManifest, loadVerifiedRelease } from '../site/releases.js';
import { pack7, unpack7, singlePair, Updater } from '../site/lib/fm1ota.js';
globalThis.crypto ??= webcrypto;
{
  const input={id:'a',name:'NOCT FM-1'},output={id:'b',name:'NOCT FM-1'};
  const ports={inputs:new Map([['a',input]]),outputs:new Map([['b',output]])};
  const selected={inputId:'a',outputId:'b'};
  assert.equal(singlePair(ports,selected).output,output);
  assert.equal(singlePair(ports,{...selected,inputId:'old'}),null);
  ports.outputs.set('extra',{...output,id:'extra'});
  assert.equal(singlePair(ports,selected),null);
  ports.outputs.delete('extra');
  ports.inputs.set('alt',{id:'alt',name:'Felucca Update'});
  assert.equal(singlePair(ports),null);
  ports.inputs.delete('alt');
  input.name=output.name='USB-MIDI';
  assert.equal(singlePair(ports),null);
  assert.equal(await new Updater(ports).find(),null);
}
const raw=new Uint8Array(1200);
const product='FM-1_9062500';
for(let i=0;i<20;i++)raw[i*48+47]=i<product.length?(product.charCodeAt(i)+i+1)&255:125;
const meta={product,bytes:raw.length,sha256:Buffer.from(await crypto.subtle.digest('SHA-256',raw)).toString('hex')};
assert.equal((await verifyPackage(raw,meta)).length,1180);
const changed=raw.slice();changed[100]^=1;
await assert.rejects(verifyPackage(changed,meta),/SHA-256/);
await assert.rejects(verifyPackage(raw.slice(1),meta),/size/);
await assert.rejects(verifyPackage(raw,{...meta,product:'FM-1_015'}),/metadata/);
await assert.rejects(verifyPackage(raw,{...meta,product:'FM-1_9062501'}),/identity/);
const bytes=Array.from({length:512},(_,i)=>i%256);
assert.deepEqual(unpack7(pack7(bytes)),bytes);
const manifest=JSON.parse(readFileSync(new URL('../site/firmware.json',import.meta.url),'utf8'));
assert.equal(manifest.schema,1);assert.deepEqual(manifest.builds,[]);
const html=readFileSync(new URL('../site/index.html',import.meta.url),'utf8');
const ids=Array.from(html.matchAll(/\bid="([^"]+)"/g),m=>m[1]);
assert.equal(new Set(ids).size,ids.length,'Page IDs must be unique');
assert.match(html,/id="install-device" disabled/);
assert.match(html,/id="ack" type="checkbox"/);
assert.match(html,/installer\.js\?v=9/);
assert.match(html,/id="read-log" class="secondary" disabled/);

// Read-only Bluetooth diagnostics: log frames and the newest disconnect reason.
const { logLine, lastDisconnect, readDeviceLog, LOG_REQUEST } = await import('../site/diag.js');
assert.deepEqual(LOG_REQUEST,[0xF0,0x7D,0x4C,0x47,0xF7]);
const frame=text=>Uint8Array.from([0xF0,0x7D,0x4C,0x47,...[...text].map(c=>c.charCodeAt(0)),0xF7]);
assert.equal(logLine(frame('computer: disconnected 3d x14')),'computer: disconnected 3d x14');
assert.equal(logLine(Uint8Array.from([0xF0,0x7D,0x4C,0x43,0x01,0xF7])),null);   // another command's frame
assert.equal(logLine(Uint8Array.from([0x90,0x3C,0x64])),null);
assert.equal(lastDisconnect(['BT ready: advertising as FM-1','computer: disconnected 3d x14','stacks 1 2 3']),0x3d);
assert.equal(lastDisconnect(['computer: disconnected 8','computer: connected 1']),8);
assert.equal(lastDisconnect(['BT ready: advertising as FM-1']),-1);
{
  const sent=[];let listener=null;
  const input={addEventListener:(n,f)=>{listener=f;},removeEventListener:(n,f)=>{if(listener===f)listener=null;}};
  const output={send:data=>{sent.push(data);listener({data:frame('no crash recorded')});listener({data:frame('computer: disconnected 13')});listener({data:Uint8Array.from([0xF8])});}};
  const lines=await readDeviceLog(input,output,20);
  assert.deepEqual(sent,[LOG_REQUEST]);                                 // exactly one read request, nothing else
  assert.deepEqual(lines,['no crash recorded','computer: disconnected 13']);
  assert.equal(listener,null);                                           // the listener is removed afterwards
}

// A long-lived tab must not verify today's download with yesterday's metadata.
const base='https://example.test/noct-fm/';
async function firmware(product,size) {
  const raw=new Uint8Array(size);
  for(let i=0;i<20;i++)raw[i*48+47]=i<product.length?(product.charCodeAt(i)+i+1)&255:125;
  const sha256=Buffer.from(await crypto.subtle.digest('SHA-256',raw)).toString('hex');
  return {raw,meta:{product,bytes:size,sha256,version:product,url:`./firmware/noct-usb-${sha256}.fwsc`}};
}
const oldBuild=await firmware('FM-1_90625000700',1200);
const newBuild=await firmware('FM-1_90625000701',1300);
const json=meta=>new Response(JSON.stringify({schema:1,builds:meta?[meta]:[]}));
let current=oldBuild;
const requests=[];
const fetchCurrent=async (url,options)=>{
  const u=new URL(url);requests.push({url:u,options});
  return u.pathname.endsWith('/firmware.json')?json(current.meta):new Response(current.raw);
};
const opened=await readReleaseManifest(base,fetchCurrent);
assert.equal(opened.meta.product,oldBuild.meta.product);
current=newBuild;
await assert.rejects(verifyPackage(newBuild.raw,opened.meta),/size/);
const loaded=await loadVerifiedRelease(base,fetchCurrent);
assert.equal(loaded.meta.product,newBuild.meta.product);
assert.equal(loaded.image.length,newBuild.raw.length-20);
assert.equal(opened.meta.product,oldBuild.meta.product);
assert.notEqual(requests[0].url.href,requests[1].url.href);
assert.ok(requests.every(r=>r.options.cache==='no-store'));
assert.equal(requests.at(-1).url.searchParams.get('sha256'),newBuild.meta.sha256);

// Deployment changes between requests: one refresh/retry, including old shared URLs.
for(const missingOldFile of [false,true]) {
  let manifests=0,packages=0;
  const fetchDuringDeploy=async url=>{
    if(new URL(url).pathname.endsWith('/firmware.json'))
      return json(++manifests===1?{...oldBuild.meta,url:'./firmware/noct-usb-alpha.fwsc'}:newBuild.meta);
    packages++;
    return missingOldFile&&packages===1?new Response('',{status:404}):new Response(newBuild.raw);
  };
  const release=await loadVerifiedRelease(base,fetchDuringDeploy);
  assert.equal(release.meta.sha256,newBuild.meta.sha256);
  assert.equal(manifests,2);assert.equal(packages,2);
}

// Corruption is never accepted, and an unchanged manifest does not cause a loop.
for(const sameSize of [false,true]) {
  let manifests=0,packages=0;
  const damaged=sameSize?newBuild.raw.slice():oldBuild.raw;
  if(sameSize)damaged[100]^=1;
  const badFetch=async url=>{
    if(new URL(url).pathname.endsWith('/firmware.json')) {manifests++;return json(newBuild.meta);}
    packages++;return new Response(damaged);
  };
  await assert.rejects(loadVerifiedRelease(base,badFetch),sameSize?/SHA-256/:/expected 1300 bytes, got 1200/);
  assert.equal(manifests,2);assert.equal(packages,1);
}
let attempts=0;
await assert.rejects(loadVerifiedRelease(base,async url=>{
  if(new URL(url).pathname.endsWith('/firmware.json'))
    return json(++attempts===1?oldBuild.meta:newBuild.meta);
  return new Response(new Uint8Array(960));
}),/size/);
assert.equal(attempts,2);
for(const url of ['https://other.test/firmware/evil.fwsc','../outside.fwsc'])
  await assert.rejects(readReleaseManifest(base,async()=>json({...newBuild.meta,url})),/address/);
await assert.rejects(loadVerifiedRelease(base,async()=>json(null)),/has been published yet/);

// Exercise the actual page module: open on the old release, then press Load
// after publishing the new release, without reloading the page or probing USB.
const elements=new Map();
globalThis.document={getElementById(id){
  if(!elements.has(id))elements.set(id,{textContent:'',checked:false,disabled:false,
    listeners:new Map(),addEventListener(name,callback){this.listeners.set(name,callback);}});
  return elements.get(id);
}};
globalThis.location=new URL(base);
globalThis.isSecureContext=true;
globalThis.navigator ??= {};
navigator.requestMIDIAccess=async()=>{throw new Error('USB must not be accessed by Load');};
globalThis.addEventListener=()=>{};
const fetchBlob=globalThis.fetch;
globalThis.fetch=fetchCurrent;
current=oldBuild;
await import('../site/installer.js?stale-page-regression');
assert.ok(elements.get('build').textContent.includes(oldBuild.meta.version));
current=newBuild;
await elements.get('load').listeners.get('click')();
assert.ok(elements.get('build').textContent.includes(newBuild.meta.version));
assert.ok(elements.get('package').textContent.includes(newBuild.meta.product));
assert.equal(elements.get('error').textContent,'');
assert.match(elements.get('status').textContent,/Package verified/);
// The download is independent from Web MIDI and uses all identity bytes.
assert.match(html,/id="download-fw"/);
const downloads=[];
document.body={appendChild(){}};
document.createElement=tag=>{
  assert.equal(tag,'a');
  return {click(){downloads.push({name:this.download,bytes:fetchBlob(this.href).then(r=>r.arrayBuffer())});},remove(){}};
};
const getFile=elements.get('download-fw');
assert.equal(getFile.disabled,false);
const prior=elements.get('package').textContent;
current=oldBuild;
current.meta.version='NOCT AFTERGLOW 0.7.0 / USB';
await getFile.listeners.get('click')();
assert.equal(downloads.length,1);
assert.equal(downloads[0].name,'noct-0.7.0.fwsc');
assert.deepEqual(new Uint8Array(await downloads[0].bytes),oldBuild.raw);
assert.equal(elements.get('package').textContent,prior);
assert.equal(elements.get('install-device').disabled,true);
current.raw[100]^=1;
await getFile.listeners.get('click')();
assert.equal(downloads.length,1);
assert.match(elements.get('download-status').textContent,/SHA-256/);
assert.equal(getFile.disabled,false);
console.log('Installer checks passed: page reload-free upgrade, package integrity, deployment races, cache isolation, bounded retries, URL validation and MIDI encoding.');
