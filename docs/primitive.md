# softshell | mark primitive

softshell's mark draws one soft disc, folded once around its filling, with its hidden lines removed. the rim of the disc is the closed boundary. the fold makes a shell with one boundary cut and one open seam, and a filling of four strata holds it open. both files come from the same geometry, `assets/mark.svg` in #000000 and `assets/mark-dark.svg` in #ffffff, each one even-odd path in a 512 × 512 viewbox.

## fold

the disc folds along a diameter onto a cylinder whose cross-section is euler's inflectional elastica, the curve a thin flexible sheet takes when it bends under end loads.

```
elastica   sin(φ/2) = k sn(s|m)      φ'' = −sin φ      curvature 2k cn(s|m)
           ξ(s) = 2E(am(s|m)|m) − s      η(s) = −2k cn(s|m)
modulus    m = 0.826115    k = 0.908909    K = 2.321050    E = 1.160525    2E(m) = K(m)
reach      |s| ≤ s0 = 0.95 K = 2.204997
disc       u² + v² ≤ R²      rim (u, v) = (R cos θ, R sin θ)
fold       x = u      y = (R/s0) ξ(s)      z = (R/s0) (η(s) + 2k)      s = s0 v / R
```

at the closure modulus the whole curve |s| ≤ `K` closes into a teardrop. the mark stops at 0.95 `K`, so the lips almost meet: each sits 0.034 `R` from the midplane at height 0.784 `R`, while the sheet bulges to 0.270 `R` below them. no part of the cross-section is straight, and the curvature at the lips is cn(s0|m) = 0.048 of its value at the fold. the coordinate v is arc length across the fold, so the map is an isometry: the disc bends without stretching and the folded rim stays one closed curve of length 2π`R`. the involution v → −v exchanges the two halves of the disc, and applying it twice returns every point to itself.

## view

```
f = (sin β cos α,  cos β cos α,  −sin α)      viewing direction
X = x cos β − y sin β
Y = (x sin β + y cos β) sin α + z cos α        Y up; the file flips Y
β = 40°    α = 25°
```

the projection is orthographic. a point of the folded disc is drawn when the ray from it toward the viewer meets no other point of the disc, tested against the elastica cross-section. the base of the mark is the contour generator, the ruling at v* = −0.1385 `R` where the viewing direction is tangent to the sheet.

## boundary cut

the near wall hides the rim for θ between −7.73° and 38.75°, an arc of 46.48° around the far end of the fold. that hidden arc is the boundary cut. the drawn rim runs from θ = 38.77°, where the far rim passes behind the near wall, to θ = 352.25°, where the near rim meets the base.

## filling and strata

four spheres on the midplane y = 0 hold the shell open, one for each stratum. a sphere of radius r at station x has its centre on the midplane, raised d r above the lip line.

| stratum | station x | radius r | rise d | centre (x, z) |
|---|---|---|---|---|
| n2 | −0.84 `R` | 0.19 `R` | 0.20 | (−0.84 `R`, 0.431 `R`) |
| n3a | −0.56 `R` | 0.21 `R` | 0.70 | (−0.56 `R`, 0.797 `R`) |
| n4 | −0.26 `R` | 0.20 `R` | 0.85 | (−0.26 `R`, 0.928 `R`) |
| n5 | 0.04 `R` | 0.16 `R` | 0.75 | (0.04 `R`, 0.904 `R`) |

their union is cut back one gap from the near wall. the concave fillet then closes that one-gap channel along most of the rim, so filling and shell print as one mass. the far rim runs into the filling, and the first stratum fills the near end of the fold, so the shell shows no empty end. one short white slit remains there, between the near rim and the first stratum.

## dimensions

| quantity | value |
|---|---|
| viewbox | 512 × 512 |
| `R` | 194.05, set so the ink is 377 wide |
| yaw β | 40° |
| elevation α | 25° |
| stroke | 34, round caps and joins |
| gap | 21, the narrowest white channel anywhere in the mark |
| concave fillet | 10.5 |
| ink box | 377 × 264.37, centred on (256, 256) |
| white region | near wall 99.7 across |
| path | one `#mark` path, even-odd, 3 subpaths, coordinates to two decimals |

stroke 34 and ink width 377 match the frac and liquidlight marks. the curves are sampled densely, unioned as stroked polylines and simplified within 0.006.

## reading

| element | meaning |
|---|---|
| disc and rim | the closed boundary of the state space |
| fold, v → −v | the involution that exchanges the two halves |
| near wall | the fixed boundary, drawn as the front layer |
| hidden rim arc | the boundary cut |
| far rim joined to the filling | the open seam, filled by its contents |
| four filling spheres | the n2, n3a, n4 and n5 strata |
