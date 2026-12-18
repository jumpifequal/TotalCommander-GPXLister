"""Offline regression for issue #2. Pass the converter path and optionally the original KML."""
from pathlib import Path
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

converter = Path(sys.argv[1]).resolve()


def convert(source, expected=0):
    dest = source.with_suffix(".gpx")
    result = subprocess.run([converter, source, dest, "--do-not-fetch-elevation"],
                            capture_output=True, timeout=15)
    assert result.returncode == expected, result.stderr
    if not expected:
        return ET.parse(dest)


with tempfile.TemporaryDirectory() as work:
    source = Path(work) / "poeng på kartet 東京.kml"
    if len(sys.argv) > 2:
        source.write_bytes(Path(sys.argv[2]).read_bytes())
        gpx = convert(source)
        assert len(gpx.findall(".//{*}wpt")) == 9
        assert len(gpx.findall(".//{*}trk")) == 1
        points = gpx.findall(".//{*}trkpt")
        assert len(points) == 6 and points[0].attrib == points[-1].attrib

    source.write_text("""<kml><Placemark><MultiGeometry>
        <Point/><Point><coordinates>  </coordinates></Point>
        <Point><coordinates>1,2,3</coordinates></Point>
        <Polygon><outerBoundaryIs><LinearRing><coordinates>0,0 8,0 0,8 0,0</coordinates>
        </LinearRing></outerBoundaryIs><innerBoundaryIs><LinearRing>
        <coordinates>1,1 2,1 1,2</coordinates></LinearRing></innerBoundaryIs></Polygon>
        <LineString><coordinates>1,1 2,2</coordinates></LineString>
        </MultiGeometry></Placemark></kml>""", encoding="utf-8")
    gpx = convert(source)
    assert len(gpx.findall(".//{*}wpt")) == 1
    assert sorted(len(t.findall(".//{*}trkpt")) for t in gpx.findall(".//{*}trk")) == [2, 4, 4]
    source.write_text("<kml><Placemark><Point><coordinates>bad</coordinates></Point></Placemark></kml>")
    convert(source, expected=1)
