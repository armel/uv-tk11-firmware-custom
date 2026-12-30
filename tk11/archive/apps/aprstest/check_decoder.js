// Runs the frame decoder of aprstest_app.c itself, its C turned into JavaScript, on frames made by an independent AX.25
// encoder, behind a model of the modem: a clock of its own that falls anywhere in the bits, and unsure near their edges.
//   node check_decoder.js aprstest_app.c
const fs=require('fs'); const c=fs.readFileSync(process.argv[2],'utf8');
const def=n=>Number(c.match(new RegExp('#define '+n+'\\s+(\\w+)'))[1].replace(/u$/i,''));
const K={FRAME_MIN:def('FRAME_MIN'),FRAME_MAX:def('FRAME_MAX'),FCS_GOOD:def('FCS_GOOD'),LINE_MAX:def('LINE_MAX'),RAW_MAX:6*def('RAW_ROW')};
function fn(name){
  const i=c.search(new RegExp('static [\\w ]+\\*?'+name+'\\(')), a=c.slice(c.indexOf('(',i)+1,c.indexOf(')',i)); let j=c.indexOf('{',i),d=0,k=j;
  do{if(c[k]=='{')d++; if(c[k]=='}')d--; k++}while(d);
  const b=c.slice(j,k).replace(/\/\*[\s\S]*?\*\//g,'').replace(/'(.)'/g,(m,x)=>String(x.charCodeAt(0))).replace(/stream_t \*const r = &g/,'const r = g')
   .replace(/bit_in\(&g/,'bit_in(g').replace(/inc\(&(.*?)\);/,'$1++;').replace('char *o = g.last;','let o = "";').replace(/const char \*const end = .*?;/,'const end = 0;')
   .replace('f->buf + 7','f.buf.slice(7)').replace("*o = '\\0';",'g.last = o;').replace(/if \(o < end\) \*o\+\+ = (.*);/,'if (o.length < K.LINE_MAX) o += String.fromCharCode($1);')
   .replace(/\((uint8_t|char)\)\(/g,'U8(').replace(/\(uint16_t\)\(/g,'U16(').replace(/\((uint8_t|char)\)(\w+)/g,'U8($2)').replace(/const (uint8_t|bool) /g,'const ')
   .replace(/\b(unsigned|uint8_t) (\w+ =)/g,'let $2').replace(/->/g,'.').replace(/\b(0x[0-9A-Fa-f]+|\d+)u\b/g,'$1').replace(/\b(FRAME_MIN|FRAME_MAX|FCS_GOOD|RAW_MAX)\b/g,'K.$1')
   .replace('== r.level;','== r.level ? 1 : 0;').replace('(v & m) != 0)','(v & m) != 0 ? 1 : 0)');
  return `function ${name}(${a.split(',').map(x=>x.trim().match(/\w*$/)[0]).filter(x=>x!='void')})${b}`}
const U8=x=>x&255,U16=x=>x&65535; let g,MODES;
const D=eval('(()=>{'+['frame_reset','streams_reset','put','put_call','keep_frame','frame_byte','bit_in','byte_in'].map(fn).join('\n')+';return {byte_in,streams_reset}})()');
const fresh=streams=>{MODES=[{streams}]; const s=()=>({level:0,buf:[]}); g={count:[{flags:0}],mode:0,up:1,good:0,wrong:0,nRaw:0,raw:[],last:'',s:[s(),s()]}; D.streams_reset()};
// the encoder
const crc=b=>{let r=0xFFFF; for(const v of b) for(let i=0;i<8;i++){const x=(r^(v>>i))&1; r>>=1; if(x) r^=0x8408} return r^0xFFFF};
if(crc(Buffer.from('123456789'))!==0x906E) throw 'encoder';
const addr=(s,last)=>{const [n,i]=s.split('-'); return [...n.padEnd(6)].map(x=>x.charCodeAt(0)<<1).concat(0x60|(i||0)<<1|(last?1:0))};
const frame=(to,from,digis,info)=>{const a=[to,from,...digis], b=a.flatMap((s,i)=>addr(s,i==a.length-1)).concat(3,0xF0,...Buffer.from(info)), f=crc(b); return b.concat(f&255,f>>8)};
const FLAG=[0,1,1,1,1,1,1,0];
function air(frames,lead=40,tail=3){const o=[]; for(let i=0;i<lead;i++)o.push(...FLAG); for(const f of frames){let n=0; for(const v of f)for(let i=0;i<8;i++){const x=v>>i&1; o.push(x); n=x?n+1:0; if(n==5){o.push(0); n=0}} for(let i=0;i<tail;i++)o.push(...FLAG)} let l=0; return o.map(x=>x?l:l^=1)}
// the modem: per = samples a bit; edge = part of a bit on each side of a change where the sample is a coin toss; off = error of the clock
const coin=()=>Math.random()<.5?1:0;
function modem(levels,{per,phase=.5,inv=0,edge=.1,off=0,noise=60,sync=true}){
  let b=[]; for(let i=0;i<noise*per;i++)b.push(coin());
  for(let k=0;;k++){const t=(k+phase)/per*(1+off), i=Math.floor(t), x=t-i; if(i>=levels.length)break; const near=x<edge?levels[i-1]:x>1-edge?levels[i+1]:levels[i]; b.push((near===undefined||near==levels[i]?levels[i]:coin())^inv)}
  for(let i=0;i<120*per;i++)b.push(coin());
  if(sync){const w=per==2?0xFFFC:0xFEFE; let r=0,at=-1; for(let i=0;i<b.length;i++){r=(r<<1|b[i])&0xFFFF; if(i>15&&(r==w||r==(w^0xFFFF))){at=i+1;break}} if(at<0)return []; b=b.slice(at)}
  const o=[]; for(let i=0;i+8<=b.length;i+=8)o.push(b.slice(i,i+8).reduce((a,x)=>a*2+x,0)); return o}
const run=(levels,o)=>{fresh(o.per); for(const v of modem(levels,o))D.byte_in(v); return g};
let bad=0; const check=(t,ok,x='')=>{console.log(ok?'ok  ':'FAIL',t,ok?'':x); if(!ok)bad++};
const f=frame('APK10P','F4HWN-7',['WIDE1-1','WIDE2-1'],'!4852.00N/00220.00E>Fusion TK11 test'), good=()=>g.good&&g.last=='F4HWN-7>APK10P !4852.00N/00220.';
for(const sync of [true,false]){let n=0,N=0,fl=1e9; for(let p=0;p<1;p+=.02)for(const inv of[0,1])for(const off of[-3e-4,0,3e-4])for(const skip of[0,3]){N++; run(air([f]).slice(skip),{per:2,phase:p,inv,off,sync}); if(good())n++; fl=Math.min(fl,g.count[0].flags)}
  check(`2 samples a bit, ${sync?'started on the flags':'listening since the noise'}: ${n} of ${N} frames, wherever the clock falls; ${fl} pairs of flags at least`,n==N)}
let n1=0,N1=0; for(let p=.02;p<1;p+=.02){N1++; run(air([f]),{per:1,phase:p}); if(good())n1++} check(`1 sample a bit: ${n1} of ${N1}, lost when the clock falls near an edge, as reported on the same chip`,n1>N1*.6&&n1<N1);
run(air([f,frame('APRS','F1ABC-12',[],'>two frames')]),{per:2}); check('two frames in one transmission, SSID 12, no digipeater',g.good&&g.last=='F1ABC-12>APRS >TWO FRAMES',g.last);
const long=x=>frame('APRS','N0CALL',['A1A','B2B'],'x'.repeat(x)); run(air([long(K.FRAME_MAX-32)]),{per:2}); check(`longest frame kept, ${K.FRAME_MAX} bytes`,g.good);
run(air([long(256),f]),{per:2}); check('a longer one is dropped, and the next one read',good());
run(air([Object.assign([...f],{20:f[20]^4})]),{per:2}); check('one wrong bit: BAD, not shown',!g.good&&g.wrong&&g.last=='');
let ok=0,fl=0; for(let i=0;i<300;i++){fresh(2); for(let k=0;k<2042;k++)D.byte_in(Math.random()*256|0); ok+=g.good; fl+=g.count[0].flags} check(`300 whole listenings of noise: ${ok} good frame, ${(fl/300).toFixed(1)} pair of flags on average`,ok==0);
fresh(2); for(let k=0;k<20;k++)D.byte_in(0xFC|0); for(let k=0;k<9000;k++)D.byte_in(k%7*37&255); check('no write past the frame, the bytes kept or the line',g.s.every(s=>s.buf.length<=K.FRAME_MAX)&&g.raw.length<=K.RAW_MAX&&g.last.length<=K.LINE_MAX);
process.exit(bad?1:0)
