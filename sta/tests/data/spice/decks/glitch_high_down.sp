* STA glitch deck: u2/A held high by u1/Z, pushed down
* Scenario default, early loads
* Measured: v_1 is its height in volts, by STA 0.186560786; w_1 how long it is above sta_half_height, by
* STA 7.85988733e-11 s above half its height
.lib 'DATA/models.lib' tt
.include 'DATA/cells.sp'
.temp 25

.param v_VDD=0.9
V_VDD VDD 0 'v_VDD'
.param v_VSS=0
V_VSS VSS 0 'v_VSS'
.param sta_half_height=0.093280393

* g: fall at 1.58556047e-09 s
V_neighbour_g neighbour_g 0 PWL( 0 0.9 1.58556047e-09 0.9 1.6616668e-09 0 )
* u1/B: fall at 7.92780234e-10 s
V_u1_B u1_B 0 PWL( 0 0.9 7.92780234e-10 0.9 8.36038568e-10 0 )
* u1: B fall to Z rise
Xu1 VDD u1_B u1_Z VDD VSS NAND2_X1
* net v
R1 u1_Z v_1 200
R2 v_1 v_2 200
C3 v_1 neighbour_g 3e-15
C4 v_2 neighbour_g 3e-15
C5 u1_Z 0 1e-15
C6 v_1 0 1e-15
C7 v_2 0 1e-15
C8 u2_Z 0 1.5e-15
Xu2 v_2 u2_Z VDD VSS INV_X1
* u2/A from its level, down
E9 glitch 0 VDD v_2 1

.tran 1e-12 2.4549038e-09
.save v(glitch)
.meas tran v_1 MAX v(glitch) FROM=1.58556047e-09 TO=2.45444703e-09
.meas tran w_1 TRIG v(glitch) VAL='sta_half_height' TD=1.58556047e-09 RISE=1
+ TARG v(glitch) VAL='sta_half_height' TD=1.58556047e-09 FALL=1
.end
