# sourced: mk name "render settings" "overs inside World" [scene]: writes name.usda over a motion scene,
# with a RenderSettings prim exporting name.pbrt; render name: renders it with husk to name.exr + name.log
mk() {
    cat > "$1.usda" <<U
#usda 1.0
(
    upAxis = "Y"
    subLayers = [@${4:-$tests/motion_scene.usda}@]
)
def Scope "Render" {
  def RenderSettings "s" {
    int2 resolution = (320, 200)
    rel products = </Render/p>
    rel camera = </World/cam>
    int pbrt:pixelSamples = 16
    string pbrt:exportPath = "$PWD/$1.pbrt"
    $2
  }
  def RenderProduct "p" {
    token productName = "$1.exr"
    rel orderedVars = </Render/c>
  }
  def RenderVar "c" {
    token dataType = "color4f"
    string sourceName = "C"
    token sourceType = "raw"
    string driver:parameters:aov:name = "C"
    token driver:parameters:aov:format = "color4f"
  }
}
over "World" {
$3
}
U
}
render() { rm -f "$1.exr" "$1.pbrt"; $HUSK -R HdPunkRayRendererPlugin -s /Render/s -f 1 -n 1 -o "$1.exr" "$1.usda" > "$1.log" 2>&1; }
