const fs=require('node:fs'), assert=require('node:assert/strict');
const {CPU,AVRTimer,AVRIOPort,AVRUSART,avrInstruction,portBConfig,portDConfig,usart0Config,timer0Config,timer1Config,timer2Config}=require('avr8js');
const flash=new Uint8Array(32768);
for(const line of fs.readFileSync(process.argv[2],'utf8').trim().split(/\r?\n/)) {
  const data=Buffer.from(line.slice(1),'hex');
  if(data[3]===0) flash.set(data.subarray(4,4+data[0]),data.readUInt16BE(1));
}
const cpu=new CPU(new Uint16Array(flash.buffer),2048);
const pb=new AVRIOPort(cpu,portBConfig),pd=new AVRIOPort(cpu,portDConfig);
const tm=[timer0Config,timer1Config,timer2Config].map(t=>new AVRTimer(cpu,t));
const uart=new AVRUSART(cpu,usart0Config,16000000);
let log='';uart.onByteTransmit=v=>log+=String.fromCharCode(v);
const edges=[];
let last=-1;
function observe(){
 const pin=(p,bit,externalHigh=false)=>{const s=p.pinState(bit);return s===1||((s===2||s===3)&&externalHigh)?1:0;};
 const now=pin(pd,7,true)*8+pin(pb,0,true)*4+pin(pb,1)*2+pin(pb,2);
 if(last!==now) {last=now;edges.push([cpu.cycles,now]);}
}
pb.addListener(observe);pd.addListener(observe);
function run(cycles){const end=cpu.cycles+cycles;while(cpu.cycles<end){avrInstruction(cpu);cpu.tick();}}
function cmd(line){for(const char of line+'\n'){uart.writeByte(char.charCodeAt(0));run(3500);}run(13000);}
run(1000000);
assert.ok(log.includes('DISARMED'));
assert.equal(last,12);
cmd('pulse');run(120000);
assert.ok(log.includes('Enter arm first'));
assert.equal(edges.filter(e=>(e[1]>>2)!==3).length,0);
cmd('arm');cmd('pulse');run(250000);
assert.ok(log.includes('PULSE DONE'));
assert.equal(last,12);
const active=edges.filter(e=>(e[1]>>2)===0);
assert.ok(active.length>900,'expected a 4 ms carrier burst; edges='+active.length);
assert.ok(!active.some(e=>(e[1]&3)===3),'overlapping active inputs');
const aRises=[],gaps=[],highs=[];
for(let i=1;i+1<active.length;++i) {
 const [t,v]=active[i], prev=active[i-1][1], next=active[i+1];
 if(v===0&&prev&&next[1]&&prev!==next[1]) gaps.push(next[0]-t);
 if(v===2&&prev===0) aRises.push(t);
 if(v&&next[1]===0) highs.push(next[0]-t);
}
function bounds(arr){return [Math.min(...arr),Math.max(...arr)];}
const periods=aRises.slice(1).map((t,i)=>t-aRises[i]);
const minMax=bounds(gaps);
console.log('AVR8js compiled Nano image: burst carrier A rising edges',aRises.length,'period cycles',bounds(periods),'non-overlap cycles',minMax,'precharge states',edges.filter(e=>e[1]===10||e[1]===5).length);
assert.ok(gaps.length>570&&minMax[0]>=12&&minMax[1]<=20);
const average=(aRises.at(-1)-aRises[0])/(aRises.length-1);
assert.ok(Math.abs(average-214)<0.1);
assert.ok(edges.some(e=>e[1]===10)&&edges.some(e=>e[1]===5));
console.log('PASS pin traces for the target-compiled Nano HEX, instrumented at emulated instruction boundaries.');
// Emulate a foreground stall inside an RJMP loop while peripherals and ISRs
// continue to run. Timer2 must turn off the still-running Timer1 burst.
cmd('arm');cmd('pulse');
assert.equal(last>>2,0);
while(!(cpu.data[0x5f]&0x80)){avrInstruction(cpu);cpu.tick();}
const resume=cpu.pc, spare=15900;
cpu.progMem[spare]=0xcfff;cpu.pc=spare;
run(140000);
assert.equal(last,12);
cpu.pc=resume;
run(700000);
assert.ok(log.includes('BURST CUTOFF. Disarmed.'));
console.log('PASS target-compiled Timer2 interrupt stopped a burst during an injected foreground stall.');
