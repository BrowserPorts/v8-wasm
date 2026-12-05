// Dedicated sample for the V8 Pipeline & IR Inspector:
// Drives a hot numeric kernel through Ignition -> Maglev -> TurboFan, then
// introduces a hidden-class and type change to trigger a speculative deopt.

export const JIT_TIERUP_GUEST = `// Hot numeric loop: tiers up Ignition -> Maglev -> TurboFan
function sumScaled(limit, scale) {
  let acc = 0;
  for (let i = 0; i < limit; i++) {
    acc = (acc + ((i * scale) | 0)) | 0;
  }
  return acc;
}

// Monomorphic property reader that optimizes for { x: Smi, y: Smi }
// then deoptimizes when called with a changed shape and float/string fields
function accumulate(point) {
  return point.x * 3 + point.y * 5;
}

let hotTotal = 0;
for (let round = 0; round < 60; round++) {
  hotTotal = (hotTotal + sumScaled(1200, (round & 7) + 1)) | 0;
}

let monoTotal = 0;
for (let i = 0; i < 20000; i++) {
  monoTotal += accumulate({ x: i & 255, y: (i * 2) & 255 });
}

// Polymorphic shape + type transition triggers an eager deopt in accumulate
const deoptValue = accumulate({ x: 1.5, y: "4", z: 9 });

console.log("hotTotal:", hotTotal);
console.log("monoTotal:", monoTotal);
console.log("deoptValue:", deoptValue);

JSON.stringify({ hotTotal, monoTotal, deoptValue });`;
