(:name "test2"
 :depth 32
 :n (:wall (:offset 0 :count 2 :pixel-size (64 192))
     :side (:offset 2 :count 2 :pixel-size (32 192))
     :top (:offset 4 :count 1 :pixel-size (64 32))
     :corner (:offset 5 :count 2 :pixel-size (32 192)))
 :frames ((:offset (0 0) :size (64 192))
          (:offset (64 0) :size (64 192))
          (:offset (128 0) :size (32 192))
          (:offset (160 0) :size (32 192))
          (:offset (192 0) :size (32 64))
          (:offset (224 0) :size (32 192))
          (:offset (256 0) :size (32 192))))
