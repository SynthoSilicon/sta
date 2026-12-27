* STA crosstalk deck: u1/A fall to u2/A rise
* Scenario default, neighbours that make it earlier; s_1 is with them
* Measured, with STA's nominal value in seconds:
*   d_1 = 7.11164742e-11 delay u1/A fall to u2/A rise
*   x_1 = -3.28621432e-11 crosstalk u2/A rise to u2/A rise
*   s_1 = 4.75338788e-11 slew u2/A rise
.lib 'DATA/models.lib' tt
.include 'DATA/cells.sp'
.temp 25

.param v_VDD=0.9
V_VDD VDD 0 'v_VDD'
.param v_VSS=0
V_VSS VSS 0 'v_VSS'

* with its neighbours still
* u1/A: fall at 8.33918759e-10 s
V_u1_A u1_A 0 PWL( 0 0.9 8.33918759e-10 0.9 8.77177093e-10 0 )
* u1: A fall to Z rise
Xu1 u1_A VDD u1_Z VDD VSS NAND2_X1
* net v
R1 u1_Z v_1 200
R2 v_1 v_2 200
C3 u1_Z 0 1e-15
C4 v_1 0 4e-15
C5 v_2 0 4e-15
C6 u2_Z 0 1.5e-15
Xu2 v_2 u2_Z VDD VSS INV_X1
* with its neighbours switching
* g: rise at 8.46719629e-10 s
V_neighbour_g neighbour_g 0 PWL( 0 0 8.46719629e-10 0 9.44483349e-10 0.9 )
* u1/A: fall at 8.33918759e-10 s
V_u1_A_2 u1_A_2 0 PWL( 0 0.9 8.33918759e-10 0.9 8.77177093e-10 0 )
* u1: A fall to Z rise
Xu1_2 u1_A_2 VDD u1_Z_2 VDD VSS NAND2_X1
* net v
R7 u1_Z_2 v_1_2 200
R8 v_1_2 v_2_2 200
C9 v_1_2 neighbour_g 3e-15
C10 v_2_2 neighbour_g 3e-15
C11 u1_Z_2 0 1e-15
C12 v_1_2 0 1e-15
C13 v_2_2 0 1e-15
C14 u2_Z_2 0 1.5e-15
Xu2_2 v_2_2 u2_Z_2 VDD VSS INV_X1

.tran 1e-12 1.66872035e-09
.save v(u1_A) v(v_2) v(v_2_2)
.meas tran d_1 TRIG v(u1_A) VAL=0.45 TD=8.33918759e-10 FALL=1
+ TARG v(v_2) VAL=0.45 TD=8.33918759e-10 RISE=1
.meas tran x_1 TRIG v(v_2) VAL=0.45 TD=8.33918759e-10 RISE=1
+ TARG v(v_2_2) VAL=0.45 TD=8.33918759e-10 RISE=1
.meas tran s_1 TRIG v(v_2_2) VAL=0.18 TD=8.33918759e-10 RISE=1
+ TARG v(v_2_2) VAL=0.72 TD=8.33918759e-10 RISE=1
.end
