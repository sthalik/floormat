;; Dots that Scheme reads as conses, so a list after a dot continues the list around it.
(foo . (bar . (baz . ()))) (foo bar baz) '(foo . (bar . (baz . '()))) (foo . (bar . baz)) (foo bar . baz)
(a . ()) (() . ()) (() . a) (a . (())) ((a . b) . (c . d)) (((a . (b)) . (c)) . (d)) (a b . (c d . (e f)))
(a (b c) . (d (e . (f)) . g)) [a . [b . [c]]] (a . [b]) [a . (b . [c])] (a . []) (a . [b . (c . (d))])
(a . 'b) (a . ,(b)) (a . `(b . ,@c)) (quote . (a)) (quote . (a . ())) '(a . (b)) ('a . 'b) '(quote . (quote . (a)))
(a .(b)) (a .
(b)) (a . ; c)
(b)) (a . #|(|# (b) #|x|# ) (a #|.|# b) (a #|b|# . c) (a . b #| c |# ; d
)
(a . .5) (a .5) (a . -.5) (a.b . (c.d)) (a |.| (b)) (a . |.|) (a #\. b) (a . #\.) (a ."b") (a . #f) (a . #\()
(<- . ((claims . ($l $event $suspect [$t . [$x . $earlier]])) . ((claims $t $event $suspect . ([$x . $earlier])))))
