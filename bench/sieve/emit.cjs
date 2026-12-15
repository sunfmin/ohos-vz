// Use the SDK's ETS parser and ArkTS 1.1 linter before es2abc.
const ts = require(process.argv[2]);
const input = require('path').resolve(process.argv[3]);
const options = {
  target: ts.ScriptTarget.ES2021,
  module: ts.ModuleKind.ESNext,
  lib: ['lib.es2021.d.ts'],
  strict: true, skipLibCheck: true, noEmitOnError: true,
  allowNonTsExtensions: true, compatibleSdkVersion: 24, compatibleSdkVersionStage: 'release'
};
const builder = ts.createIncrementalProgramForArkTs({ rootNames: [input], options });
const program = builder.getProgram();
const src = program.getSourceFile(input);
if (src?.scriptKind !== ts.ScriptKind.ETS) throw Error('expected ETS');
const diagnostics = [
  ...ts.getPreEmitDiagnostics(program),
  ...ts.ArkTSLinter_1_1.runArkTSLinter(builder, src, () => {}, '1.1')
];
if (diagnostics.length) {
  for (const d of diagnostics) console.error(ts.flattenDiagnosticMessageText(d.messageText, '\n'));
  process.exit(1);
}
const result = program.emit(src, (_, text) => require('fs').writeFileSync('sieve.js', text));
if (result.emitSkipped) throw Error('ETS emit failed');
