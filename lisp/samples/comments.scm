;; Comments, and items that #; skips.
(a #;b c) #;(d (e "f") . 'g) h #;"s" #;1 #;#t #;#\a (i #;()) (#;j) #; ; k
 #|l|# m n #;#;o p q #;(r #;(s) #;t u) v
'#;a b `#;'a #;,@(b) c #;''a (d #;'e)
(a . #;b c) (a #;b . c) (a . b #;c #;(d)) (a . (b) #;(c)) (a #;x b . #;(y . z) (c #;(d) . #;e f))
#| one #| nested |# #;( |# (a #| b |# c)
(<- (claims $l $event $suspect [$t $x])
    (claims $t $event $suspect [$x])
    #;(near $t $l)
    (!= $l $x))
#;last
