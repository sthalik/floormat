(:name "foo"
 :depth 42
 :pass-mode shoot-through
 :n (:wall (:offset 0 :count 1)
     :top (:from-rotation w))
 :w (:wall (:offset 0 :count 1 :pixel-size (42 192) :mirrored #t)
     :side (:pixel-size (42 192))
     :top (:offset 1 :count 12 :pixel-size (192 42))
     :corner (:offset 2 :count 1 :pixel-size (42 192)))
 :frames ((:offset (0 0) :size (64 192))
          (:offset (64 0) :size (64 64))
          (:offset (128 0) :size (64 64))))
