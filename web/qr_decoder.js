/**
 * qr_decoder.js - Pure-JS ISO/IEC 18004 QR Code decoder (Versions 1..10, EC L/M/Q/H).
 * Zero external dependencies; works offline in every browser (iOS Safari, Android Chrome,
 * Windows/macOS Chrome/Edge, Firefox) for both live getUserMedia video and photo uploads.
 *
 * Exposes: window.piGuiQrDecode(rgbaUint8Clamped, width, height) -> string | null
 */
(function (global) {
  "use strict";

  /* ==================== GF(256) (poly 0x11D) & Reed-Solomon ==================== */
  var GF_EXP = new Uint8Array(512);
  var GF_LOG = new Uint8Array(256);
  (function () {
    var v = 1;
    for (var i = 0; i < 255; i++) {
      GF_EXP[i] = v;
      GF_LOG[v] = i;
      v <<= 1;
      if (v & 0x100) v ^= 0x11d;
    }
    for (var j = 255; j < 512; j++) GF_EXP[j] = GF_EXP[j - 255];
  })();

  function gfMul(a, b) {
    if (a === 0 || b === 0) return 0;
    return GF_EXP[GF_LOG[a] + GF_LOG[b]];
  }
  function gfInv(a) {
    if (a === 0) return 0;
    return GF_EXP[255 - GF_LOG[a]];
  }

  function rsCorrect(cw, ecCount) {
    var n = cw.length;
    var syn = new Uint8Array(ecCount);
    var anyErr = false;
    for (var i = 0; i < ecCount; i++) {
      var evalVal = 0;
      var x = GF_EXP[i];
      for (var j = 0; j < n; j++) {
        evalVal = gfMul(evalVal, x) ^ cw[j];
      }
      syn[i] = evalVal;
      if (evalVal !== 0) anyErr = true;
    }
    if (!anyErr) return true;

    /* Berlekamp-Massey */
    var C = new Uint8Array(ecCount + 1);
    var B = new Uint8Array(ecCount + 1);
    C[0] = 1;
    B[0] = 1;
    var L = 0;
    var m = 1;
    var b = 1;
    for (var r = 0; r < ecCount; r++) {
      var d = syn[r];
      for (var k = 1; k <= L; k++) {
        d ^= gfMul(C[k], syn[r - k]);
      }
      if (d === 0) {
        m++;
      } else {
        var T = C.slice();
        var coef = gfMul(d, gfInv(b));
        for (var k2 = 0; k2 + m <= ecCount; k2++) {
          C[k2 + m] ^= gfMul(coef, B[k2]);
        }
        if (2 * L <= r) {
          L = r + 1 - L;
          B = T;
          b = d;
          m = 1;
        } else {
          m++;
        }
      }
    }
    if (L === 0 || L * 2 > ecCount) return false;

    /* Chien search */
    var errPos = [];
    for (var p = 0; p < n; p++) {
      var xInv = GF_EXP[(255 - p) % 255];
      var sum = C[0];
      var xp = xInv;
      for (var k3 = 1; k3 <= L; k3++) {
        sum ^= gfMul(C[k3], xp);
        xp = gfMul(xp, xInv);
      }
      if (sum === 0) {
        errPos.push(n - 1 - p);
      }
    }
    if (errPos.length !== L) return false;

    /* Error evaluator Omega(x) = (S(x) * C(x)) mod x^ecCount */
    var omega = new Uint8Array(ecCount);
    for (var i2 = 0; i2 < ecCount; i2++) {
      var v2 = 0;
      for (var j2 = 0; j2 <= L && j2 <= i2; j2++) {
        v2 ^= gfMul(C[j2], syn[i2 - j2]);
      }
      omega[i2] = v2;
    }

    /* Forney algorithm */
    for (var e = 0; e < errPos.length; e++) {
      var pos = errPos[e];
      var pow = n - 1 - pos;
      var xInv2 = GF_EXP[(255 - pow) % 255];
      var num = 0;
      var xk = 1;
      for (var i3 = 0; i3 < ecCount; i3++) {
        num ^= gfMul(omega[i3], xk);
        xk = gfMul(xk, xInv2);
      }
      var den = 0;
      var xk2 = 1;
      for (var i4 = 1; i4 <= L; i4 += 2) {
        den ^= gfMul(C[i4], xk2);
        xk2 = gfMul(xk2, gfMul(xInv2, xInv2));
      }
      if (den === 0) return false;
      var mag = gfMul(num, gfInv(den));
      cw[pos] ^= mag;
    }

    /* Re-verify syndromes == 0 */
    for (var s = 0; s < ecCount; s++) {
      var ev = 0;
      var xs = GF_EXP[s];
      for (var jj = 0; jj < n; jj++) ev = gfMul(ev, xs) ^ cw[jj];
      if (ev !== 0) return false;
    }
    return true;
  }

  /* ==================== ISO/IEC 18004 Tables (Versions 1..10) ==================== */
  /* Alignment centers per version (index = version) */
  var ALIGN_POS = [
    [],
    [],
    [6, 18],
    [6, 22],
    [6, 26],
    [6, 30],
    [6, 34],
    [6, 22, 38],
    [6, 24, 42],
    [6, 26, 46],
    [6, 28, 50],
  ];

  /* Block specs indexed by [version][ecIdx] where ecIdx: 0=M, 1=L, 2=H, 3=Q
     Each entry: [ecPerBlock, g1Blocks, g1Data, g2Blocks, g2Data] */
  var EC_BLOCKS = [
    null,
    /* V1 */ [[10, 1, 16, 0, 0], [7, 1, 19, 0, 0], [17, 1, 9, 0, 0], [13, 1, 13, 0, 0]],
    /* V2 */ [[16, 1, 28, 0, 0], [10, 1, 34, 0, 0], [28, 1, 16, 0, 0], [22, 1, 22, 0, 0]],
    /* V3 */ [[26, 1, 44, 0, 0], [15, 1, 55, 0, 0], [22, 2, 13, 0, 0], [18, 2, 17, 0, 0]],
    /* V4 */ [[18, 2, 32, 0, 0], [20, 1, 80, 0, 0], [16, 4, 9, 0, 0], [26, 2, 24, 0, 0]],
    /* V5 */ [[24, 2, 43, 0, 0], [26, 1, 108, 0, 0], [22, 2, 11, 2, 12], [18, 2, 15, 2, 16]],
    /* V6 */ [[16, 4, 27, 0, 0], [18, 2, 68, 0, 0], [28, 4, 15, 0, 0], [24, 4, 19, 0, 0]],
    /* V7 */ [[18, 4, 31, 0, 0], [20, 2, 78, 0, 0], [26, 4, 13, 1, 14], [18, 2, 14, 4, 15]],
    /* V8 */ [[22, 2, 38, 2, 39], [24, 2, 97, 0, 0], [26, 4, 14, 2, 15], [22, 4, 18, 2, 19]],
    /* V9 */ [[22, 3, 36, 2, 37], [30, 2, 116, 0, 0], [24, 4, 12, 4, 13], [20, 4, 16, 4, 17]],
    /* V10 */ [[26, 4, 43, 1, 44], [18, 2, 68, 2, 69], [28, 6, 15, 2, 16], [24, 6, 19, 2, 20]],
  ];

  /* Valid 15-bit format codewords (unmasked) for data 0..31 */
  var FORMAT_VALID = new Int32Array(32);
  (function () {
    for (var d = 0; d < 32; d++) {
      var rem = d << 10;
      for (var b = 14; b >= 10; b--) {
        if (rem & (1 << b)) rem ^= 0x537 << (b - 10);
      }
      FORMAT_VALID[d] = (d << 10) | rem;
    }
  })();

  function popcnt15(x) {
    var c = 0;
    while (x) {
      x &= x - 1;
      c++;
    }
    return c;
  }

  function decodeFormatBits(raw15) {
    var unmasked = raw15 ^ 0x5412;
    var bestD = -1;
    var bestDist = 4;
    for (var d = 0; d < 32; d++) {
      var dist = popcnt15(unmasked ^ FORMAT_VALID[d]);
      if (dist < bestDist) {
        bestDist = dist;
        bestD = d;
      }
    }
    return bestD;
  }

  /* ==================== Binarization ==================== */
  function toGray(rgba, w, h) {
    var gray = new Uint8Array(w * h);
    for (var i = 0, p = 0; i < gray.length; i++, p += 4) {
      gray[i] = (rgba[p] * 77 + rgba[p + 1] * 150 + rgba[p + 2] * 29) >> 8;
    }
    return gray;
  }

  function binarizeAdaptive(gray, w, h) {
    var sw = w + 1;
    var integ = new Uint32Array(sw * (h + 1));
    for (var y = 0; y < h; y++) {
      var rowSum = 0;
      var yOff = y * w;
      var iOff = (y + 1) * sw;
      var pOff = y * sw;
      for (var x = 0; x < w; x++) {
        rowSum += gray[yOff + x];
        integ[iOff + x + 1] = integ[pOff + x + 1] + rowSum;
      }
    }
    var r = Math.max(12, Math.min(48, Math.floor(Math.min(w, h) / 14)));
    var bin = new Uint8Array(w * h);
    for (var y2 = 0; y2 < h; y2++) {
      var y0 = y2 - r; if (y0 < 0) y0 = 0;
      var y1 = y2 + r + 1; if (y1 > h) y1 = h;
      var i0 = y0 * sw;
      var i1 = y1 * sw;
      var gRow = y2 * w;
      for (var x2 = 0; x2 < w; x2++) {
        var x0 = x2 - r; if (x0 < 0) x0 = 0;
        var x1 = x2 + r + 1; if (x1 > w) x1 = w;
        var area = (x1 - x0) * (y1 - y0);
        var sum = integ[i1 + x1] - integ[i0 + x1] - integ[i1 + x0] + integ[i0 + x0];
        bin[gRow + x2] = gray[gRow + x2] * area < sum - 8 * area ? 1 : 0;
      }
    }
    return bin;
  }

  function binarizeOtsu(gray, w, h) {
    var hist = new Uint32Array(256);
    var total = w * h;
    for (var i = 0; i < total; i++) hist[gray[i]]++;
    var sumAll = 0;
    for (var t = 0; t < 256; t++) sumAll += t * hist[t];
    var sumB = 0, wB = 0, maxVar = -1, thr = 128;
    for (var t2 = 0; t2 < 256; t2++) {
      wB += hist[t2];
      if (wB === 0) continue;
      var wF = total - wB;
      if (wF === 0) break;
      sumB += t2 * hist[t2];
      var mB = sumB / wB;
      var mF = (sumAll - sumB) / wF;
      var between = wB * wF * (mB - mF) * (mB - mF);
      if (between > maxVar) {
        maxVar = between;
        thr = t2;
      }
    }
    var bin = new Uint8Array(total);
    for (var k = 0; k < total; k++) bin[k] = gray[k] <= thr ? 1 : 0;
    return bin;
  }

  /* ==================== Finder Pattern Detection ==================== */
  function match11311(r0, r1, r2, r3, r4) {
    var total = r0 + r1 + r2 + r3 + r4;
    if (total < 7) return 0;
    var u = total / 7.0;
    var tol = u * 0.55;
    if (
      Math.abs(r0 - u) < tol &&
      Math.abs(r1 - u) < tol &&
      Math.abs(r2 - 3 * u) < 3 * tol &&
      Math.abs(r3 - u) < tol &&
      Math.abs(r4 - u) < tol
    ) {
      return u;
    }
    return 0;
  }

  function crossCheckAxis(bin, w, h, cx, cy, dx, dy, maxCount, expTotal) {
    var c = [0, 0, 0, 0, 0];
    var x = Math.round(cx);
    var y = Math.round(cy);
    if (x < 0 || x >= w || y < 0 || y >= h || bin[y * w + x] !== 1) return null;

    var i = 0;
    while (x - i * dx >= 0 && x - i * dx < w && y - i * dy >= 0 && y - i * dy < h &&
           bin[(y - i * dy) * w + (x - i * dx)] === 1) {
      c[2]++; i++;
    }
    if (c[2] > maxCount) return null;
    while (x - i * dx >= 0 && x - i * dx < w && y - i * dy >= 0 && y - i * dy < h &&
           bin[(y - i * dy) * w + (x - i * dx)] === 0 && c[1] <= maxCount) {
      c[1]++; i++;
    }
    if (c[1] === 0 || c[1] > maxCount) return null;
    while (x - i * dx >= 0 && x - i * dx < w && y - i * dy >= 0 && y - i * dy < h &&
           bin[(y - i * dy) * w + (x - i * dx)] === 1 && c[0] <= maxCount) {
      c[0]++; i++;
    }
    if (c[0] === 0 || c[0] > maxCount) return null;

    var j = 1;
    while (x + j * dx >= 0 && x + j * dx < w && y + j * dy >= 0 && y + j * dy < h &&
           bin[(y + j * dy) * w + (x + j * dx)] === 1) {
      c[2]++; j++;
    }
    if (c[2] > maxCount * 2) return null;
    while (x + j * dx >= 0 && x + j * dx < w && y + j * dy >= 0 && y + j * dy < h &&
           bin[(y + j * dy) * w + (x + j * dx)] === 0 && c[3] <= maxCount) {
      c[3]++; j++;
    }
    if (c[3] === 0 || c[3] > maxCount) return null;
    while (x + j * dx >= 0 && x + j * dx < w && y + j * dy >= 0 && y + j * dy < h &&
           bin[(y + j * dy) * w + (x + j * dx)] === 1 && c[4] <= maxCount) {
      c[4]++; j++;
    }
    if (c[4] === 0 || c[4] > maxCount) return null;

    var total = c[0] + c[1] + c[2] + c[3] + c[4];
    if (Math.abs(total - expTotal) > expTotal * 0.6) return null;
    var u = match11311(c[0], c[1], c[2], c[3], c[4]);
    if (!u) return null;
    var endCoord = (dx !== 0 ? x + j * dx : y + j * dy);
    var center = endCoord - c[4] - c[3] - c[2] * 0.5;
    return { center: center, mod: u };
  }

  function findFinders(bin, w, h) {
    var clusters = [];
    var rowStep = Math.max(1, Math.floor(h / 260));
    var st = [0, 0, 0, 0, 0];

    function addHit(cx, cy, mod) {
      for (var k = 0; k < clusters.length; k++) {
        var cl = clusters[k];
        if (
          Math.abs(cl.x - cx) <= cl.mod * 2.5 &&
          Math.abs(cl.y - cy) <= cl.mod * 2.5 &&
          Math.abs(cl.mod - mod) <= Math.max(2.0, cl.mod * 0.6)
        ) {
          var n = cl.count + 1;
          cl.x = (cl.x * cl.count + cx) / n;
          cl.y = (cl.y * cl.count + cy) / n;
          cl.mod = (cl.mod * cl.count + mod) / n;
          cl.count = n;
          return;
        }
      }
      clusters.push({ x: cx, y: cy, mod: mod, count: 1 });
    }

    for (var y = rowStep - 1; y < h; y += rowStep) {
      st[0] = st[1] = st[2] = st[3] = st[4] = 0;
      var curState = 0;
      var rowOff = y * w;
      for (var x = 0; x < w; x++) {
        var dark = bin[rowOff + x] === 1;
        if (dark) {
          if (curState & 1) curState++;
          st[curState]++;
        } else {
          if ((curState & 1) === 0) {
            if (curState === 4) {
              var u = match11311(st[0], st[1], st[2], st[3], st[4]);
              if (u > 0) {
                var cx = x - st[4] - st[3] - st[2] * 0.5;
                var vRes = crossCheckAxis(bin, w, h, cx, y, 0, 1, Math.ceil(st[2] * 1.2), u * 7);
                if (vRes) {
                  var hRes = crossCheckAxis(bin, w, h, cx, vRes.center, 1, 0, Math.ceil(st[2] * 1.2), u * 7);
                  if (hRes) {
                    var dRes = crossCheckAxis(bin, w, h, hRes.center, vRes.center, 1, 1, Math.ceil(st[2] * 1.4), u * 7);
                    if (dRes) {
                      addHit(hRes.center, vRes.center, (u + vRes.mod + hRes.mod) / 3.0);
                    }
                  }
                }
              }
              st[0] = st[2]; st[1] = st[3]; st[2] = st[4]; st[3] = 1; st[4] = 0;
              curState = 3;
            } else {
              curState++;
              st[curState]++;
            }
          } else {
            st[curState]++;
          }
        }
      }
    }

    clusters.sort(function (a, b) { return b.count - a.count; });
    return clusters.slice(0, 12);
  }

  /* ==================== Geometry & Homography ==================== */
  function dist(a, b) {
    var dx = a.x - b.x, dy = a.y - b.y;
    return Math.sqrt(dx * dx + dy * dy);
  }

  function orderFinders(a, b, c) {
    var dab = dist(a, b), dbc = dist(b, c), dca = dist(c, a);
    var tl, p1, p2;
    if (dbc >= dab && dbc >= dca) { tl = a; p1 = b; p2 = c; }
    else if (dca >= dab && dca >= dbc) { tl = b; p1 = a; p2 = c; }
    else { tl = c; p1 = a; p2 = b; }
    /* Cross product (p1 - tl) x (p2 - tl): in screen coords (+x right, +y down),
       (TR - TL) x (BL - TL) > 0 */
    var cross = (p1.x - tl.x) * (p2.y - tl.y) - (p1.y - tl.y) * (p2.x - tl.x);
    if (cross < 0) return { tl: tl, tr: p2, bl: p1 };
    return { tl: tl, tr: p1, bl: p2 };
  }

  function findAlignment(bin, w, h, estX, estY, mod) {
    var maxR = Math.max(4, Math.round(mod * 3.5));
    var best = null;
    var bestScore = -1;
    var x0 = Math.max(2, Math.round(estX - maxR));
    var x1 = Math.min(w - 3, Math.round(estX + maxR));
    var y0 = Math.max(2, Math.round(estY - maxR));
    var y1 = Math.min(h - 3, Math.round(estY + maxR));
    var step = Math.max(1, Math.floor(mod * 0.5));
    for (var y = y0; y <= y1; y += step) {
      for (var x = x0; x <= x1; x += step) {
        if (bin[y * w + x] !== 1) continue;
        /* Check horizontal 1:1:1 dark-light-dark around (x, y) */
        var lx = x, rx = x;
        while (lx > 0 && bin[y * w + lx - 1] === 1 && x - lx < mod * 2) lx--;
        while (rx < w - 1 && bin[y * w + rx + 1] === 1 && rx - x < mod * 2) rx++;
        var dw = rx - lx + 1;
        if (dw < mod * 0.4 || dw > mod * 2.0) continue;
        var wlx = lx - 1, wrx = rx + 1;
        while (wlx > 0 && bin[y * w + wlx] === 0 && lx - wlx < mod * 2.2) wlx--;
        while (wrx < w - 1 && bin[y * w + wrx] === 0 && wrx - rx < mod * 2.2) wrx++;
        if (bin[y * w + wlx] !== 1 || bin[y * w + wrx] !== 1) continue;
        var cx = (lx + rx) * 0.5;
        var ly = y, ry = y;
        while (ly > 0 && bin[(ly - 1) * w + Math.round(cx)] === 1 && y - ly < mod * 2) ly--;
        while (ry < h - 1 && bin[(ry + 1) * w + Math.round(cx)] === 1 && ry - y < mod * 2) ry++;
        var dh = ry - ly + 1;
        if (dh < mod * 0.4 || dh > mod * 2.0) continue;
        var wly = ly - 1, wry = ry + 1;
        while (wly > 0 && bin[wly * w + Math.round(cx)] === 0 && ly - wly < mod * 2.2) wly--;
        while (wry < h - 1 && bin[wry * w + Math.round(cx)] === 0 && wry - ry < mod * 2.2) wry++;
        if (bin[wly * w + Math.round(cx)] !== 1 || bin[wry * w + Math.round(cx)] !== 1) continue;
        var cy = (ly + ry) * 0.5;
        var dEst = Math.hypot(cx - estX, cy - estY);
        var score = 1000 - dEst;
        if (score > bestScore) {
          bestScore = score;
          best = { x: cx, y: cy };
        }
      }
    }
    return best;
  }

  /* Solve 8x8 linear system for projective homography mapping 4 source pts -> 4 dst pts */
  function computeHomography(src, dst) {
    var A = [];
    for (var i = 0; i < 4; i++) {
      var u = src[i][0], v = src[i][1];
      var x = dst[i][0], y = dst[i][1];
      A.push([u, v, 1, 0, 0, 0, -x * u, -x * v, x]);
      A.push([0, 0, 0, u, v, 1, -y * u, -y * v, y]);
    }
    for (var col = 0; col < 8; col++) {
      var piv = col;
      for (var r = col + 1; r < 8; r++) {
        if (Math.abs(A[r][col]) > Math.abs(A[piv][col])) piv = r;
      }
      if (Math.abs(A[piv][col]) < 1e-10) return null;
      var tmp = A[col]; A[col] = A[piv]; A[piv] = tmp;
      var div = A[col][col];
      for (var k = col; k <= 8; k++) A[col][k] /= div;
      for (var r2 = 0; r2 < 8; r2++) {
        if (r2 === col) continue;
        var f = A[r2][col];
        for (var k2 = col; k2 <= 8; k2++) A[r2][k2] -= f * A[col][k2];
      }
    }
    return [A[0][8], A[1][8], A[2][8], A[3][8], A[4][8], A[5][8], A[6][8], A[7][8], 1];
  }

  /* ==================== Matrix Decode ==================== */
  function buildFunctionMask(ver, N) {
    var fn = new Uint8Array(N * N);
    function markRect(x0, y0, w, h) {
      for (var y = y0; y < y0 + h; y++) {
        if (y < 0 || y >= N) continue;
        for (var x = x0; x < x0 + w; x++) {
          if (x < 0 || x >= N) continue;
          fn[y * N + x] = 1;
        }
      }
    }
    /* Finders + separators + format areas */
    markRect(0, 0, 9, 9);
    markRect(N - 8, 0, 8, 9);
    markRect(0, N - 8, 9, 8);
    /* Timing patterns */
    for (var i = 0; i < N; i++) {
      fn[6 * N + i] = 1;
      fn[i * N + 6] = 1;
    }
    /* Alignment patterns */
    var ap = ALIGN_POS[ver];
    for (var a = 0; a < ap.length; a++) {
      for (var b = 0; b < ap.length; b++) {
        var cx = ap[a], cy = ap[b];
        if ((cx <= 8 && cy <= 8) || (cx >= N - 9 && cy <= 8) || (cx <= 8 && cy >= N - 9)) continue;
        markRect(cx - 2, cy - 2, 5, 5);
      }
    }
    /* Version info for V >= 7 */
    if (ver >= 7) {
      markRect(N - 11, 0, 3, 6);
      markRect(0, N - 11, 6, 3);
    }
    return fn;
  }

  function maskBit(mask, r, c) {
    switch (mask) {
      case 0: return ((r + c) & 1) === 0;
      case 1: return (r & 1) === 0;
      case 2: return c % 3 === 0;
      case 3: return (r + c) % 3 === 0;
      case 4: return (((r >> 1) + Math.floor(c / 3)) & 1) === 0;
      case 5: return ((r * c) % 2 + (r * c) % 3) === 0;
      case 6: return (((r * c) % 2 + (r * c) % 3) & 1) === 0;
      case 7: return (((r + c) % 2 + (r * c) % 3) & 1) === 0;
      default: return false;
    }
  }

  function decodeMatrix(mat, ver) {
    var N = 4 * ver + 17;
    /* Format copy 1: (0..5,8), (7,8), (8,8), (8,7), (8,5..0) -> bits 14..0 */
    var f1Coords = [
      [0, 8], [1, 8], [2, 8], [3, 8], [4, 8], [5, 8], [7, 8], [8, 8],
      [8, 7], [8, 5], [8, 4], [8, 3], [8, 2], [8, 1], [8, 0],
    ];
    var f2Coords = [
      [8, N - 1], [8, N - 2], [8, N - 3], [8, N - 4], [8, N - 5], [8, N - 6], [8, N - 7],
      [N - 8, 8], [N - 7, 8], [N - 6, 8], [N - 5, 8], [N - 4, 8], [N - 3, 8], [N - 2, 8], [N - 1, 8],
    ];
    var raw1 = 0, raw2 = 0;
    for (var i = 0; i < 15; i++) {
      raw1 = (raw1 << 1) | mat[f1Coords[i][1] * N + f1Coords[i][0]];
      raw2 = (raw2 << 1) | mat[f2Coords[i][1] * N + f2Coords[i][0]];
    }
    var fmt = decodeFormatBits(raw1);
    if (fmt < 0) fmt = decodeFormatBits(raw2);
    if (fmt < 0) return null;

    var ecIdx = (fmt >> 3) & 3;
    var mask = fmt & 7;
    var spec = EC_BLOCKS[ver][ecIdx];
    var ecPerBlock = spec[0], g1N = spec[1], g1D = spec[2], g2N = spec[3], g2D = spec[4];
    var totalBlocks = g1N + g2N;
    var totalData = g1N * g1D + g2N * g2D;
    var totalCW = totalData + totalBlocks * ecPerBlock;

    var fn = buildFunctionMask(ver, N);
    var codewords = new Uint8Array(totalCW);
    var cwIdx = 0, curByte = 0, bitCnt = 0;
    var up = true;
    for (var col = N - 1; col >= 1; col -= 2) {
      if (col === 6) col--;
      for (var step = 0; step < N; step++) {
        var row = up ? N - 1 - step : step;
        for (var dx = 0; dx < 2; dx++) {
          var c = col - dx;
          if (fn[row * N + c]) continue;
          var bit = mat[row * N + c] ^ (maskBit(mask, row, c) ? 1 : 0);
          curByte = (curByte << 1) | bit;
          bitCnt++;
          if (bitCnt === 8) {
            if (cwIdx < totalCW) codewords[cwIdx++] = curByte;
            curByte = 0;
            bitCnt = 0;
          }
        }
      }
      up = !up;
    }
    if (cwIdx < totalCW) return null;

    /* De-interleave blocks */
    var blocks = [];
    for (var b1 = 0; b1 < g1N; b1++) blocks.push({ dLen: g1D, cw: new Uint8Array(g1D + ecPerBlock) });
    for (var b2 = 0; b2 < g2N; b2++) blocks.push({ dLen: g2D, cw: new Uint8Array(g2D + ecPerBlock) });

    var maxD = Math.max(g1D, g2D);
    var pos = 0;
    for (var iD = 0; iD < maxD; iD++) {
      for (var b = 0; b < totalBlocks; b++) {
        if (iD < blocks[b].dLen) blocks[b].cw[iD] = codewords[pos++];
      }
    }
    for (var iE = 0; iE < ecPerBlock; iE++) {
      for (var b3 = 0; b3 < totalBlocks; b3++) {
        blocks[b3].cw[blocks[b3].dLen + iE] = codewords[pos++];
      }
    }

    var dataBytes = new Uint8Array(totalData);
    var dOff = 0;
    for (var b4 = 0; b4 < totalBlocks; b4++) {
      if (!rsCorrect(blocks[b4].cw, ecPerBlock)) return null;
      for (var k = 0; k < blocks[b4].dLen; k++) dataBytes[dOff++] = blocks[b4].cw[k];
    }

    return decodeDataBitstream(dataBytes, ver);
  }

  function decodeDataBitstream(bytes, ver) {
    var bitPos = 0;
    var totalBits = bytes.length * 8;
    function readBits(n) {
      if (bitPos + n > totalBits) return -1;
      var v = 0;
      for (var i = 0; i < n; i++) {
        v = (v << 1) | ((bytes[bitPos >> 3] >> (7 - (bitPos & 7))) & 1);
        bitPos++;
      }
      return v;
    }

    var ALNUM = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";
    var outBytes = [];
    var isV10 = ver >= 10;

    while (bitPos + 4 <= totalBits) {
      var mode = readBits(4);
      if (mode === 0 || mode < 0) break;
      if (mode === 7) {
        /* ECI: skip assignment number */
        var b0 = readBits(8);
        if (b0 < 0) return null;
        if ((b0 & 0xc0) === 0x80) readBits(8);
        else if ((b0 & 0xe0) === 0xc0) readBits(16);
      } else if (mode === 4) {
        /* Byte mode */
        var len = readBits(isV10 ? 16 : 8);
        if (len < 0) return null;
        for (var i = 0; i < len; i++) {
          var bv = readBits(8);
          if (bv < 0) return null;
          outBytes.push(bv);
        }
      } else if (mode === 2) {
        /* Alphanumeric */
        var alen = readBits(isV10 ? 11 : 9);
        if (alen < 0) return null;
        while (alen >= 2) {
          var v2 = readBits(11);
          if (v2 < 0) return null;
          outBytes.push(ALNUM.charCodeAt(Math.floor(v2 / 45)));
          outBytes.push(ALNUM.charCodeAt(v2 % 45));
          alen -= 2;
        }
        if (alen === 1) {
          var v1 = readBits(6);
          if (v1 < 0) return null;
          outBytes.push(ALNUM.charCodeAt(v1));
        }
      } else if (mode === 1) {
        /* Numeric */
        var nlen = readBits(isV10 ? 12 : 10);
        if (nlen < 0) return null;
        while (nlen >= 3) {
          var n3 = readBits(10);
          if (n3 < 0) return null;
          var s3 = String(n3).padStart(3, "0");
          for (var c3 = 0; c3 < 3; c3++) outBytes.push(s3.charCodeAt(c3));
          nlen -= 3;
        }
        if (nlen === 2) {
          var n2 = readBits(7);
          if (n2 < 0) return null;
          var s2 = String(n2).padStart(2, "0");
          outBytes.push(s2.charCodeAt(0), s2.charCodeAt(1));
        } else if (nlen === 1) {
          var n1 = readBits(4);
          if (n1 < 0) return null;
          outBytes.push(48 + n1);
        }
      } else {
        return null;
      }
    }
    if (outBytes.length === 0) return null;
    try {
      return new TextDecoder("utf-8").decode(new Uint8Array(outBytes));
    } catch (e) {
      var s = "";
      for (var z = 0; z < outBytes.length; z++) s += String.fromCharCode(outBytes[z]);
      return s;
    }
  }

  function tryDecodeBinary(bin, w, h) {
    var finders = findFinders(bin, w, h);
    if (finders.length < 3) return null;

    var limit = Math.min(finders.length, 8);
    for (var i = 0; i < limit; i++) {
      for (var j = i + 1; j < limit; j++) {
        for (var k = j + 1; k < limit; k++) {
          var a = finders[i], b = finders[j], c = finders[k];
          var maxM = Math.max(a.mod, b.mod, c.mod);
          var minM = Math.min(a.mod, b.mod, c.mod);
          if (maxM > minM * 1.9) continue;

          var ord = orderFinders(a, b, c);
          var tl = ord.tl, tr = ord.tr, bl = ord.bl;
          var dTop = dist(tl, tr), dLeft = dist(tl, bl);
          if (dTop < 14 || dLeft < 14) continue;
          if (Math.max(dTop, dLeft) > Math.min(dTop, dLeft) * 1.45) continue;

          var avgMod = (tl.mod + tr.mod + bl.mod) / 3.0;
          var estDim = Math.round((dTop + dLeft) / (2.0 * avgMod)) + 7;
          var estVer = Math.round((estDim - 17) / 4.0);
          var tryVers = [];
          for (var dv = 0; dv <= 1; dv++) {
            var vPlus = estVer + dv;
            var vMinus = estVer - dv;
            if (vPlus >= 1 && vPlus <= 10 && tryVers.indexOf(vPlus) < 0) tryVers.push(vPlus);
            if (vMinus >= 1 && vMinus <= 10 && tryVers.indexOf(vMinus) < 0) tryVers.push(vMinus);
          }

          for (var vi = 0; vi < tryVers.length; vi++) {
            var ver = tryVers[vi];
            var N = 4 * ver + 17;
            var H = null;
            if (ver >= 2) {
              var s = (N - 10) / (N - 7);
              var estAx = tl.x + s * (tr.x - tl.x) + s * (bl.x - tl.x);
              var estAy = tl.y + s * (tr.y - tl.y) + s * (bl.y - tl.y);
              var al = findAlignment(bin, w, h, estAx, estAy, avgMod);
              if (al) {
                H = computeHomography(
                  [[3.5, 3.5], [N - 3.5, 3.5], [3.5, N - 3.5], [N - 6.5, N - 6.5]],
                  [[tl.x, tl.y], [tr.x, tr.y], [bl.x, bl.y], [al.x, al.y]]
                );
              }
            }
            if (!H) {
              var brX = tr.x + bl.x - tl.x;
              var brY = tr.y + bl.y - tl.y;
              H = computeHomography(
                [[3.5, 3.5], [N - 3.5, 3.5], [3.5, N - 3.5], [N - 3.5, N - 3.5]],
                [[tl.x, tl.y], [tr.x, tr.y], [bl.x, bl.y], [brX, brY]]
              );
            }
            if (!H) continue;

            var mat = new Uint8Array(N * N);
            var outOfBounds = false;
            for (var my = 0; my < N; my++) {
              var py = my + 0.5;
              for (var mx = 0; mx < N; mx++) {
                var px = mx + 0.5;
                var denom = H[6] * px + H[7] * py + H[8];
                var ix = Math.round((H[0] * px + H[1] * py + H[2]) / denom);
                var iy = Math.round((H[3] * px + H[4] * py + H[5]) / denom);
                if (ix < 0 || ix >= w || iy < 0 || iy >= h) {
                  outOfBounds = true;
                  break;
                }
                mat[my * N + mx] = bin[iy * w + ix];
              }
              if (outOfBounds) break;
            }
            if (outOfBounds) continue;

            var text = decodeMatrix(mat, ver);
            if (text !== null) return text;
          }
        }
      }
    }
    return null;
  }

  function decodeRgba(rgba, w, h) {
    if (!rgba || w < 21 || h < 21) return null;
    var gray = toGray(rgba, w, h);
    var res = tryDecodeBinary(binarizeAdaptive(gray, w, h), w, h);
    if (res !== null) return res;
    return tryDecodeBinary(binarizeOtsu(gray, w, h), w, h);
  }

  global.piGuiQrDecode = decodeRgba;
})(typeof window !== "undefined" ? window : globalThis);
