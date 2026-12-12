xof 0303txt 0032
AnimTicksPerSecond { 24; }
Frame Root {
  FrameTransformMatrix { 1.0,0.0,0.0,0.0, 0.0,1.0,0.0,0.0, 0.0,0.0,1.0,0.0, 0.0,0.0,0.0,1.0;; }
  Mesh Triangle {
    3;
    0.0;0.0;0.0;,
    1.0;0.0;0.0;,
    0.0;1.0;0.0;;
    1;
    3;0,1,2;;
  }
}
AnimationSet Move {
  Animation {
    { Root }
    AnimationKey {
      2;
      2;
      0;3;1.0,0.0,0.0;;,
      48;3;3.0,0.0,0.0;;;
    }
  }
}
