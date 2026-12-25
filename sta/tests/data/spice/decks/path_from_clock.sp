* STA path deck: clk rise to r2/D fall
* Scenario default, late delays
* Measured, with STA's nominal value in seconds:
*   a_1 = 0 arrival clk rise to c0/A rise
*   d_1 = 0 delay clk rise to c0/A rise
*   s_1 = 3.75e-11 slew c0/A rise
*   a_2 = 4.6365e-11 arrival clk rise to c0/Z rise
*   d_2 = 4.6365e-11 delay c0/A rise to c0/Z rise
*   s_2 = 3.77925e-11 slew c0/Z rise
*   a_3 = 4.6365e-11 arrival clk rise to cg/CK rise
*   d_3 = 0 delay c0/Z rise to cg/CK rise
*   s_3 = 3.77925e-11 slew cg/CK rise
*   a_4 = 1.56553272e-10 arrival clk rise to cg/GCK rise
*   d_4 = 1.10188272e-10 delay cg/CK rise to cg/GCK rise
*   s_4 = 8.7797767e-11 slew cg/GCK rise
*   a_5 = 1.57393272e-10 arrival clk rise to r1/CK rise
*   d_5 = 8.4e-13 delay cg/GCK rise to r1/CK rise
*   s_5 = 8.7797767e-11 slew r1/CK rise
*   a_6 = 2.67389004e-10 arrival clk rise to r1/Q rise
*   d_6 = 1.09995732e-10 delay r1/CK rise to r1/Q rise
*   s_6 = 3.44498883e-11 slew r1/Q rise
*   a_7 = 2.67389004e-10 arrival clk rise to u1/A rise
*   d_7 = 0 delay r1/Q rise to u1/A rise
*   s_7 = 3.44498883e-11 slew u1/A rise
*   a_8 = 3.26718331e-10 arrival clk rise to u1/Z fall
*   d_8 = 5.93293274e-11 delay u1/A rise to u1/Z fall
*   s_8 = 5.99551992e-11 slew u1/Z fall
*   a_9 = 3.30768179e-10 arrival clk rise to side/A fall
*   d_9 = 4.04984745e-12 delay u1/Z fall to side/A fall
*   s_9 = 5.99977634e-11 slew side/A fall
*   a_10 = 3.71197709e-10 arrival clk rise to side/Z rise
*   d_10 = 4.04295303e-11 delay side/A fall to side/Z rise
*   s_10 = 2.79597652e-11 slew side/Z rise
*   a_11 = 3.71197709e-10 arrival clk rise to u2/B rise
*   d_11 = 0 delay side/Z rise to u2/B rise
*   s_11 = 2.79597652e-11 slew u2/B rise
*   a_12 = 4.33517248e-10 arrival clk rise to u2/Z fall
*   d_12 = 6.23195389e-11 delay u2/B rise to u2/Z fall
*   s_12 = 4.15745683e-11 slew u2/Z fall
*   a_13 = 4.33517248e-10 arrival clk rise to r2/D fall
*   d_13 = 0 delay u2/Z fall to r2/D fall
*   s_13 = 4.15745683e-11 slew r2/D fall
.lib 'DATA/models.lib' tt
.include 'DATA/cells.sp'
.temp 25

.param v_VDD=0.9
V_VDD VDD 0 'v_VDD'
.param v_VSS=0
V_VSS VSS 0 'v_VSS'

* net clk
* clk: rise at 3.10470588e-09 s
V_clk clk 0 PWL( 0 0 3.10470588e-09 0 3.16720588e-09 0.9 )
* c0: A rise to Z rise
Xc0 clk c0_Z VDD VSS CKBUF_X1
* net k
C1 c0_Z 0 1.8e-15
* cg: CK rise to GCK rise
Xcg c0_Z VDD cg_GCK VDD VSS ICG_X1
* net g
R2 cg_GCK g_1 300
C3 cg_GCK 0 1e-15
C4 g_1 0 1e-15
* r1: CK rise to Q rise
V_r1_RN r1_RN 0 PWL( 0 0 1.55235294e-09 0 1.61485294e-09 0.9 )
Xr1 VDD g_1 r1_RN r1_Q VDD VSS DFFR_X1
* net q1
C5 r1_Q 0 2.2e-15
* u1: A rise to Z fall
Xu1 r1_Q VDD u1_Z VDD VSS NAND2_X1
* net n1
R6 u1_Z n1_1 500
R7 n1_1 n1_2 500
C8 u1_Z 0 2e-15
C9 n1_1 0 2e-15
C10 n1_2 0 2e-15
C11 n1_2 0 2.1e-15
* side: A fall to Z rise
Xside n1_1 side_Z VDD VSS INV_X1
* net x
* u2: B rise to Z fall
Xu2 VSS VSS side_Z u2_Z VDD VSS AOI21_X1
* net n2
C12 u2_Z 0 1.5e-15

.tran 1e-12 4.65744288e-09
.save v(c0_Z) v(cg_GCK) v(clk) v(g_1) v(n1_1) v(r1_Q) v(side_Z) v(u1_Z) v(u2_Z)
.meas tran a_1 TRIG v(clk) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(clk) VAL=0.45 TD=3.10470588e-09 RISE=1
.meas tran d_1 TRIG v(clk) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(clk) VAL=0.45 TD=3.10470588e-09 RISE=1
.meas tran s_1 TRIG v(clk) VAL=0.18 TD=3.10470588e-09 RISE=1
+ TARG v(clk) VAL=0.72 TD=3.10470588e-09 RISE=1
.meas tran a_2 TRIG v(clk) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(c0_Z) VAL=0.45 TD=3.10470588e-09 RISE=1
.meas tran d_2 TRIG v(clk) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(c0_Z) VAL=0.45 TD=3.10470588e-09 RISE=1
.meas tran s_2 TRIG v(c0_Z) VAL=0.18 TD=3.10470588e-09 RISE=1
+ TARG v(c0_Z) VAL=0.72 TD=3.10470588e-09 RISE=1
.meas tran a_3 TRIG v(clk) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(c0_Z) VAL=0.45 TD=3.10470588e-09 RISE=1
.meas tran d_3 TRIG v(c0_Z) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(c0_Z) VAL=0.45 TD=3.10470588e-09 RISE=1
.meas tran s_3 TRIG v(c0_Z) VAL=0.18 TD=3.10470588e-09 RISE=1
+ TARG v(c0_Z) VAL=0.72 TD=3.10470588e-09 RISE=1
.meas tran a_4 TRIG v(clk) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(cg_GCK) VAL=0.45 TD=3.10470588e-09 RISE=1
.meas tran d_4 TRIG v(c0_Z) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(cg_GCK) VAL=0.45 TD=3.10470588e-09 RISE=1
.meas tran s_4 TRIG v(cg_GCK) VAL=0.18 TD=3.10470588e-09 RISE=1
+ TARG v(cg_GCK) VAL=0.72 TD=3.10470588e-09 RISE=1
.meas tran a_5 TRIG v(clk) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(g_1) VAL=0.45 TD=3.10470588e-09 RISE=1
.meas tran d_5 TRIG v(cg_GCK) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(g_1) VAL=0.45 TD=3.10470588e-09 RISE=1
.meas tran s_5 TRIG v(g_1) VAL=0.18 TD=3.10470588e-09 RISE=1
+ TARG v(g_1) VAL=0.72 TD=3.10470588e-09 RISE=1
.meas tran a_6 TRIG v(clk) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(r1_Q) VAL=0.45 TD=3.10470588e-09 RISE=1
.meas tran d_6 TRIG v(g_1) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(r1_Q) VAL=0.45 TD=3.10470588e-09 RISE=1
.meas tran s_6 TRIG v(r1_Q) VAL=0.18 TD=3.10470588e-09 RISE=1
+ TARG v(r1_Q) VAL=0.72 TD=3.10470588e-09 RISE=1
.meas tran a_7 TRIG v(clk) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(r1_Q) VAL=0.45 TD=3.10470588e-09 RISE=1
.meas tran d_7 TRIG v(r1_Q) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(r1_Q) VAL=0.45 TD=3.10470588e-09 RISE=1
.meas tran s_7 TRIG v(r1_Q) VAL=0.18 TD=3.10470588e-09 RISE=1
+ TARG v(r1_Q) VAL=0.72 TD=3.10470588e-09 RISE=1
.meas tran a_8 TRIG v(clk) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(u1_Z) VAL=0.45 TD=3.10470588e-09 FALL=1
.meas tran d_8 TRIG v(r1_Q) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(u1_Z) VAL=0.45 TD=3.10470588e-09 FALL=1
.meas tran s_8 TRIG v(u1_Z) VAL=0.72 TD=3.10470588e-09 FALL=1
+ TARG v(u1_Z) VAL=0.18 TD=3.10470588e-09 FALL=1
.meas tran a_9 TRIG v(clk) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(n1_1) VAL=0.45 TD=3.10470588e-09 FALL=1
.meas tran d_9 TRIG v(u1_Z) VAL=0.45 TD=3.10470588e-09 FALL=1
+ TARG v(n1_1) VAL=0.45 TD=3.10470588e-09 FALL=1
.meas tran s_9 TRIG v(n1_1) VAL=0.72 TD=3.10470588e-09 FALL=1
+ TARG v(n1_1) VAL=0.18 TD=3.10470588e-09 FALL=1
.meas tran a_10 TRIG v(clk) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(side_Z) VAL=0.45 TD=3.10470588e-09 RISE=1
.meas tran d_10 TRIG v(n1_1) VAL=0.45 TD=3.10470588e-09 FALL=1
+ TARG v(side_Z) VAL=0.45 TD=3.10470588e-09 RISE=1
.meas tran s_10 TRIG v(side_Z) VAL=0.18 TD=3.10470588e-09 RISE=1
+ TARG v(side_Z) VAL=0.72 TD=3.10470588e-09 RISE=1
.meas tran a_11 TRIG v(clk) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(side_Z) VAL=0.45 TD=3.10470588e-09 RISE=1
.meas tran d_11 TRIG v(side_Z) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(side_Z) VAL=0.45 TD=3.10470588e-09 RISE=1
.meas tran s_11 TRIG v(side_Z) VAL=0.18 TD=3.10470588e-09 RISE=1
+ TARG v(side_Z) VAL=0.72 TD=3.10470588e-09 RISE=1
.meas tran a_12 TRIG v(clk) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(u2_Z) VAL=0.45 TD=3.10470588e-09 FALL=1
.meas tran d_12 TRIG v(side_Z) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(u2_Z) VAL=0.45 TD=3.10470588e-09 FALL=1
.meas tran s_12 TRIG v(u2_Z) VAL=0.72 TD=3.10470588e-09 FALL=1
+ TARG v(u2_Z) VAL=0.18 TD=3.10470588e-09 FALL=1
.meas tran a_13 TRIG v(clk) VAL=0.45 TD=3.10470588e-09 RISE=1
+ TARG v(u2_Z) VAL=0.45 TD=3.10470588e-09 FALL=1
.meas tran d_13 TRIG v(u2_Z) VAL=0.45 TD=3.10470588e-09 FALL=1
+ TARG v(u2_Z) VAL=0.45 TD=3.10470588e-09 FALL=1
.meas tran s_13 TRIG v(u2_Z) VAL=0.72 TD=3.10470588e-09 FALL=1
+ TARG v(u2_Z) VAL=0.18 TD=3.10470588e-09 FALL=1
.end
