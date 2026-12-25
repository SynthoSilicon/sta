* STA path deck: r1/CK rise to r2/D fall
* Scenario default, late delays
* Measured, with STA's nominal value in seconds:
*   a_1 = 1.09995732e-10 arrival r1/CK rise to r1/Q rise
*   d_1 = 1.09995732e-10 delay r1/CK rise to r1/Q rise
*   s_1 = 3.44498883e-11 slew r1/Q rise
*   a_2 = 1.09995732e-10 arrival r1/CK rise to u1/A rise
*   d_2 = 0 delay r1/Q rise to u1/A rise
*   s_2 = 3.44498883e-11 slew u1/A rise
*   a_3 = 1.69325059e-10 arrival r1/CK rise to u1/Z fall
*   d_3 = 5.93293274e-11 delay u1/A rise to u1/Z fall
*   s_3 = 5.99551992e-11 slew u1/Z fall
*   a_4 = 1.73374907e-10 arrival r1/CK rise to side/A fall
*   d_4 = 4.04984745e-12 delay u1/Z fall to side/A fall
*   s_4 = 5.99977634e-11 slew side/A fall
*   a_5 = 2.13804437e-10 arrival r1/CK rise to side/Z rise
*   d_5 = 4.04295303e-11 delay side/A fall to side/Z rise
*   s_5 = 2.79597652e-11 slew side/Z rise
*   a_6 = 2.13804437e-10 arrival r1/CK rise to u2/B rise
*   d_6 = 0 delay side/Z rise to u2/B rise
*   s_6 = 2.79597652e-11 slew u2/B rise
*   a_7 = 2.76123976e-10 arrival r1/CK rise to u2/Z fall
*   d_7 = 6.23195389e-11 delay u2/B rise to u2/Z fall
*   s_7 = 4.15745683e-11 slew u2/Z fall
*   a_8 = 2.76123976e-10 arrival r1/CK rise to r2/D fall
*   d_8 = 0 delay u2/Z fall to r2/D fall
*   s_8 = 4.15745683e-11 slew r2/D fall
.lib 'DATA/models.lib' tt
.include 'DATA/cells.sp'
.temp 25

.param v_VDD=0.9
V_VDD VDD 0 'v_VDD'
.param v_VSS=0
V_VSS VSS 0 'v_VSS'

* r1/CK: rise at 2.4751328e-09 s
V_r1_CK r1_CK 0 PWL( 0 0 2.4751328e-09 0 2.62146241e-09 0.9 )
* r1: CK rise to Q rise
V_r1_RN r1_RN 0 PWL( 0 0 1.2375664e-09 0 1.38389601e-09 0.9 )
Xr1 VDD r1_CK r1_RN r1_Q VDD VSS DFFR_X1
* net q1
C1 r1_Q 0 2.2e-15
* u1: A rise to Z fall
Xu1 r1_Q VDD u1_Z VDD VSS NAND2_X1
* net n1
R2 u1_Z n1_1 500
R3 n1_1 n1_2 500
C4 u1_Z 0 2e-15
C5 n1_1 0 2e-15
C6 n1_2 0 2e-15
C7 n1_2 0 2.1e-15
* side: A fall to Z rise
Xside n1_1 side_Z VDD VSS INV_X1
* net x
* u2: B rise to Z fall
Xu2 VSS VSS side_Z u2_Z VDD VSS AOI21_X1
* net n2
C8 r2_Q 0 2e-15
Xr2 u2_Z VSS r2_Q VDD VSS DFF_X1

.tran 1e-12 3.71369941e-09
.save v(n1_1) v(r1_CK) v(r1_Q) v(side_Z) v(u1_Z) v(u2_Z)
.meas tran a_1 TRIG v(r1_CK) VAL=0.45 TD=2.4751328e-09 RISE=1
+ TARG v(r1_Q) VAL=0.45 TD=2.4751328e-09 RISE=1
.meas tran d_1 TRIG v(r1_CK) VAL=0.45 TD=2.4751328e-09 RISE=1
+ TARG v(r1_Q) VAL=0.45 TD=2.4751328e-09 RISE=1
.meas tran s_1 TRIG v(r1_Q) VAL=0.18 TD=2.4751328e-09 RISE=1
+ TARG v(r1_Q) VAL=0.72 TD=2.4751328e-09 RISE=1
.meas tran a_2 TRIG v(r1_CK) VAL=0.45 TD=2.4751328e-09 RISE=1
+ TARG v(r1_Q) VAL=0.45 TD=2.4751328e-09 RISE=1
.meas tran d_2 TRIG v(r1_Q) VAL=0.45 TD=2.4751328e-09 RISE=1
+ TARG v(r1_Q) VAL=0.45 TD=2.4751328e-09 RISE=1
.meas tran s_2 TRIG v(r1_Q) VAL=0.18 TD=2.4751328e-09 RISE=1
+ TARG v(r1_Q) VAL=0.72 TD=2.4751328e-09 RISE=1
.meas tran a_3 TRIG v(r1_CK) VAL=0.45 TD=2.4751328e-09 RISE=1
+ TARG v(u1_Z) VAL=0.45 TD=2.4751328e-09 FALL=1
.meas tran d_3 TRIG v(r1_Q) VAL=0.45 TD=2.4751328e-09 RISE=1
+ TARG v(u1_Z) VAL=0.45 TD=2.4751328e-09 FALL=1
.meas tran s_3 TRIG v(u1_Z) VAL=0.72 TD=2.4751328e-09 FALL=1
+ TARG v(u1_Z) VAL=0.18 TD=2.4751328e-09 FALL=1
.meas tran a_4 TRIG v(r1_CK) VAL=0.45 TD=2.4751328e-09 RISE=1
+ TARG v(n1_1) VAL=0.45 TD=2.4751328e-09 FALL=1
.meas tran d_4 TRIG v(u1_Z) VAL=0.45 TD=2.4751328e-09 FALL=1
+ TARG v(n1_1) VAL=0.45 TD=2.4751328e-09 FALL=1
.meas tran s_4 TRIG v(n1_1) VAL=0.72 TD=2.4751328e-09 FALL=1
+ TARG v(n1_1) VAL=0.18 TD=2.4751328e-09 FALL=1
.meas tran a_5 TRIG v(r1_CK) VAL=0.45 TD=2.4751328e-09 RISE=1
+ TARG v(side_Z) VAL=0.45 TD=2.4751328e-09 RISE=1
.meas tran d_5 TRIG v(n1_1) VAL=0.45 TD=2.4751328e-09 FALL=1
+ TARG v(side_Z) VAL=0.45 TD=2.4751328e-09 RISE=1
.meas tran s_5 TRIG v(side_Z) VAL=0.18 TD=2.4751328e-09 RISE=1
+ TARG v(side_Z) VAL=0.72 TD=2.4751328e-09 RISE=1
.meas tran a_6 TRIG v(r1_CK) VAL=0.45 TD=2.4751328e-09 RISE=1
+ TARG v(side_Z) VAL=0.45 TD=2.4751328e-09 RISE=1
.meas tran d_6 TRIG v(side_Z) VAL=0.45 TD=2.4751328e-09 RISE=1
+ TARG v(side_Z) VAL=0.45 TD=2.4751328e-09 RISE=1
.meas tran s_6 TRIG v(side_Z) VAL=0.18 TD=2.4751328e-09 RISE=1
+ TARG v(side_Z) VAL=0.72 TD=2.4751328e-09 RISE=1
.meas tran a_7 TRIG v(r1_CK) VAL=0.45 TD=2.4751328e-09 RISE=1
+ TARG v(u2_Z) VAL=0.45 TD=2.4751328e-09 FALL=1
.meas tran d_7 TRIG v(side_Z) VAL=0.45 TD=2.4751328e-09 RISE=1
+ TARG v(u2_Z) VAL=0.45 TD=2.4751328e-09 FALL=1
.meas tran s_7 TRIG v(u2_Z) VAL=0.72 TD=2.4751328e-09 FALL=1
+ TARG v(u2_Z) VAL=0.18 TD=2.4751328e-09 FALL=1
.meas tran a_8 TRIG v(r1_CK) VAL=0.45 TD=2.4751328e-09 RISE=1
+ TARG v(u2_Z) VAL=0.45 TD=2.4751328e-09 FALL=1
.meas tran d_8 TRIG v(u2_Z) VAL=0.45 TD=2.4751328e-09 FALL=1
+ TARG v(u2_Z) VAL=0.45 TD=2.4751328e-09 FALL=1
.meas tran s_8 TRIG v(u2_Z) VAL=0.72 TD=2.4751328e-09 FALL=1
+ TARG v(u2_Z) VAL=0.18 TD=2.4751328e-09 FALL=1
.end
