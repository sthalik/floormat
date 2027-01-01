;; Everything the reader shares with Scheme. Curly brackets are left out: Guile reads them as names.
(define-syntax-rule (swap! a b) (let ((tmp a)) (set! a b) (set! b tmp)))
(define (make-rule head . goals) `(<- ,head ,@goals))
'a ''a '() `(1 `(2 ,(3 ,x))) `(a . ,b) '(a . 'b) , c ,@ d ' ; a comment between
e '#| a block comment #| in another |# |# f
(a . (b c)) (a . (b . (c . ()))) (a . (b . c)) [a [b] (c)] ()
#t #f (#t . #f) 0.5 -2.25 +7 -0 007 1000000.0625 1+ 1- - + -x a.b a#b x' don't a'b' 'x' b''c
"" "two\nlines" "a \"quoted\" \\ one" "tab\there; no comment" |two words| |a;b| || |#t| |12| zażółć "zażółć ʹ"
#\a #\A (#\() (#\)) #\; #\" #\' #\# #\\ #\| #\, #\` #\. #\1 #\x '#\t (#\f . #\ż) #\ʹ #\😀 a#b
#\alarm #\backspace #\delete #\escape #\newline #\null #\return #\space #\tab
#\Space #\NEWLINE #\linefeed #\Page #\nul #\Esc #\vtab #\x41 #\x17C #\xa #\x000061 (#\ ) (#\
) #\x1f #\x1F600
(<- (claims $l $event $suspect [$t $x]) ; somebody one level removed tells a friend
    (claims $t $event $suspect [$x])
    (acquainted $t $l)
    (!= $l $x))
