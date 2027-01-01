#!/usr/bin/perl
# usage: count-steps-by-structure.pl clang|gcc|msvc HEADERS NUM_RULES…|most-rules|most-rules-with-types
# Run it in an empty directory, with the compiler in PATH and floormat set to a checkout with build/<compiler>-release.
# Prints the steps that reading each text takes, to within 0.3%, found by compiling it with different limits.
# With most-rules, prints how many rules fit in one text at the compiler's default limit, to within 2%.
# With most-rules-with-types, the text's type has to compile too.
use strict;
use warnings;

my ($compiler, $headers, @amounts) = @ARGV;
my $f = $ENV{floormat} or die "set floormat to a checkout with built release directories\n";
my @includes = map { my $x = $_; map { "-I$f/$_/$x/src" } 'external', "build/$compiler-release/external" } 'corrade', 'magnum';
my @defines = ('-DFLOORMAT_64', '-DFM_NO_DEBUG3', "-I$headers", "-I$f", "-I$f/include", @includes);
my @gnu_flags = ('-std=c++26', '-fno-rtti', '-w', '-fsyntax-only', @defines, '-include', "$f/compat/prelude.hpp");
my %commands = (
    clang => ['clang++', @gnu_flags, '-fconstexpr-steps='],
    gcc => ['g++', @gnu_flags, '-fconstexpr-ops-limit='],
    msvc => ['cl', qw(-nologo -std:c++latest -permissive- -Zc:preprocessor -Zc:__cplusplus -utf-8 -EHsc -GR- -Zs -w), @defines,
             '-FIcompat/prelude.hpp', '-constexpr:steps'],
);
my @command = @{$commands{$compiler}};
my $limit_flag = pop @command;
my $has_types = "@amounts" eq 'most-rules-with-types';
my $is_most_rules = $has_types || "@amounts" eq 'most-rules';

my $gossip = '(<- (claims $l $event $suspect [$t $x]) (claims $t $event $suspect [$x]) (acquainted $t $l) (!= $l $x))';
(my $own_names = $gossip) =~ s/\(claims/(claims#/;
$own_names =~ s/acquainted/friend#/;
(my $without_lists = $gossip) =~ tr/()[]//d;
(my $on_six_lines = $gossip) =~ s/ \(/\n    (/g;
my @structures = (
    ['short rule' => '(<- (knows $a $e) (friends $b $a) (knows $b $e))'],
    ['gossip rule' => $gossip],
    ['gossip, 2 own names' => $own_names],
    ['gossip, no inner lists' => "($without_lists)"],
    ['gossip, indented, comment' => "; A friend hears it unless they told it.\n$on_six_lines"],
    ['12 conditions' => '(<- (accuses $a $x $e) (knows $a $e) (kind $e murder) (place $e $p) (time $e $t) (seen $a $x $p $t) (motive $x $v) '
        . '(victim $e $v) (alive $a) (alive $x) (trusts $a $w) (claims $w $e $x []) (!= $a $x))'],
    ['column names' => '(<- {claims who: $l event: $e suspect: $s tellers: [$t $x]} {claims who: $t event: $e suspect: $s tellers: [$x]} '
        . '{acquainted who: $t other: $l} (!= $l $x))'],
    ['numbers' => '(<- (trusts $a $b 0.75) (age $a $n) (< 18 $n 65) (seen $b 3 $m) (>= $m 0.125) (distance $a $b 12.5))'],
    ['strings' => '(<- (says $a "I saw them leave the tavern after midnight.") (knows $a $e) (kind $e "murder"))'],
    ['10 lists deep' => '(<- (knows $a $e) (not (or (dead $a) (and (asleep $a) (not (dreams $a (of (events (seen (by $e)))))))))'
        . ')'],
);

sub is_compiled
{
    my ($file, @flags) = @_;
    return system("@command @flags $file > $file.log 2>&1") == 0;
}

sub write_source
{
    my ($file, $amount, $rule) = @_;
    my $text = join "\n", map { my $n = sprintf '%04d', $_ * 37 % 10000; $rule =~ s/#/$n/gr } 1 .. $amount;
    open my $out, '>', $file or die "$file: $!";
    binmode $out;
    print $out "#include \"types.hpp\"\nconstexpr auto tree = floormat::lisp::read_literal(R\"--($text)--\");\n",
        "static_assert(!tree.has_error());\n", $has_types ? "floormat::lisp::type_of<tree>* type;\n" : '';
    close $out;
    return length $text;
}

sub print_most_rules
{
    my ($name, $rule) = @_;
    (my $file = lc "$name.cpp") =~ tr/a-z0-9.-/_/c;
    my ($from, $to) = (0, 0);
    while (!$to || $to - $from > $to / 50)
    {
        my $middle = !$to ? 2 * $from || 256 : int(($from + $to) / 2);
        write_source($file, $middle, $rule);
        is_compiled($file) ? $from = $middle : ($to = $middle);
    }
    write_source($file, $to, $rule);
    is_compiled($file);
    open my $log, '<', "$file.log";
    my ($error) = grep { /error/ } <$log>;
    $error =~ s/^.*$error//;
    $error =~ s/\s+/ /g;
    print join("\t", $compiler, $name, $from, $to, substr $error, 0, 90), "\n";
}

# Prints 0 steps when the text doesn't compile even with the highest limit.
sub print_steps
{
    my ($name, $rule, $amount) = @_;
    (my $file = lc "$name-$amount.cpp") =~ tr/a-z0-9.-/_/c;
    my $length = write_source($file, $amount, $rule);
    my ($from, $to) = (0, 2_000_000_000);
    my $middle = 1000 + $length * ($compiler eq 'gcc' ? 300 : 24);
    if (is_compiled($file, "$limit_flag$to"))
    {
        while ($to - $from > $to / 300)
        {
            is_compiled($file, "$limit_flag$middle") ? $to = $middle : ($from = $middle);
            $middle = !$from ? int($to / 2) : $to > 3 * $from ? $from * 2 : int(($from + $to) / 2);
        }
    }
    else
    {
        $to = 0;
    }
    (my $rest = $rule) =~ s/;.*\n//g;
    my $num_strings = () = $rest =~ /"[^"]*"/g;
    $rest =~ s/"[^"]*"/ /g;
    my $num_lists = $rest =~ tr/([{//;
    my @words = $rest =~ /[^\s()\[\]{}]+/g;
    my $num_numbers = grep { /^[\d.]+$/ } @words;
    print join("\t", $compiler, $name, $amount, $to, $length, $num_lists, @words - $num_numbers, $num_numbers, $num_strings), "\n";
}

my @cases = $is_most_rules ? @structures
    : (['empty text', '', 0], map { my $amount = $_; map { [@$_, $amount] } @structures } sort { $b <=> $a } @amounts);
$| = 1;
my $num_children = 0;
for my $case (@cases)
{
    if ($num_children == 12)
    {
        wait;
        $num_children--;
    }
    $num_children++;
    if (!fork)
    {
        $is_most_rules ? print_most_rules(@$case) : print_steps(@$case);
        exit;
    }
}
1 while wait != -1;
