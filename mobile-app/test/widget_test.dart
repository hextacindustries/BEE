// Smoke test: the app boots straight to the HIVE home (Queen visible) with the BEE-picker panel,
// no BLE adapter required and no pre-connect lockout screen.
import 'package:flutter_test/flutter_test.dart';
import 'package:bee_queen/main.dart';

void main() {
  testWidgets('boots to HIVE home with a BEE picker', (tester) async {
    await tester.pumpWidget(const QueenApp());
    // HIVE is the home screen even with nothing connected…
    expect(find.text('HIVE'), findsWidgets);
    // …and the lower-half picker offers to find a BEE.
    expect(find.text('SELECT A BEE'), findsOneWidget);
    // The global `bee` singleton starts a periodic peer-reaper Timer in its
    // constructor; cancel it before the test ends so it isn't left pending.
    bee.dispose();
  });
}
