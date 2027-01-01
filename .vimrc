set ts=4 sw=4 st=4 expandtab

" 1. Define custom colors (Yellow background, Black text)
"highlight StructTypes ctermbg=black ctermfg=green guibg=black guifg=green
highlight StructTypes ctermfg=green guifg=green ctermbg=NONE guibg=NONE
highlight DataTypes ctermfg=lightgreen guifg=lightgreen ctermbg=NONE guibg=NONE
highlight DataFunctions ctermfg=darkgreen guifg=darkgreen

highlight EagleTypeOps ctermfg=darkyellow guifg=darkyellow

highlight MemoryOps   ctermfg=lightred guifg=lightred

augroup CustomTodoWords
  autocmd!
  autocmd Syntax * call matchadd('Todo', '\v<(NOTE|INFO|PIGGY|MARK)>')
augroup END

autocmd VimEnter,WinEnter * call matchadd('DataTypes', '\<record_id_t\>', -1)
autocmd VimEnter,WinEnter * call matchadd('DataTypes', '\<NumericValue64\>', -1)

autocmd VimEnter,WinEnter * call matchadd('DataTypes', '\<EagleQueryComponent_Type\>', -1)
autocmd VimEnter,WinEnter * call matchadd('DataTypes', '\<EagleSchema_Field_Type\>', -1)
autocmd VimEnter,WinEnter * call matchadd('DataTypes', '\<EagleDBGlobal_Flags\>', -1)

" 2. Automatically link the word to the color group on startup
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleTable\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleTableRecord\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleTableRecord_Field\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleTableRecord_Fields\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleDB\>', -1)

autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleTableFieldMap\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleTableFieldMap_Item\>', -1)

autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<FieldData\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<QueryResults\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<HashItem\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<HashMap\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<ChainItem\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<ChainMap_ChainStart\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<ChainMap\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<Multi64Hashes\>', -1)

autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<_FieldUpdate_ChangedFields\>', -1)

autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleSet_PositiveUnique64Map\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleSet_PositiveUnique64_AddlDataMap\>', -1)

autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<_EagleFilterJoin_StageRecordIdExclusions\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<_EagleFilterJoin_StageRecordIdExclusions_List\>', -1)

autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<_EagleFilterJoin_TertiaryJoinOnRequiredIds\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<_EagleFilterJoin_TertiaryJoinOnRequiredIds_List\>', -1)

autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleTable_RecordsInfo\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleTable_UpdateInfo\>', -1)

autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleJoin\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleJoin_List\>', -1)

autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleTableIndex\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<AS_EAGLETABLE_INDEX_NUMERIC64\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleTableIndex_Bytes\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleTableIndex_Numeric64\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleTableIndex_Type\>', -1)

autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleRBTree\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleRBTree_Node\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleRBTree_signed\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleRBTree_float\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleRBTree_Node_signed\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleRBTree_Path_Level\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleRBTree_Path_Dir\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleRBTree_unsigned\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleRBTree_Node_unsigned\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleRBTree_unsigned_with0\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleRBTree_Node_unsigned_with0\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleRBTree_multi64hash\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleRBTree_Node_multi64hash\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleRBTree_RecordIdsInfo\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleRBTree_Balance_ReplacedNodeList\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleRBTree_SearchFunction_unsigned\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleRBTree_SearchFunction_signed\>', -1)

autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleDumpItem\>', -1)

autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<uint64_t_list\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<bytes_t\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<bytes_t_list\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<sized_ptr_t\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<record_ids_association_info\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<sized_ptr_t_list\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<sized_ptr_t_lists\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<hashed_sized_ptr_t\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<hashed_sized_ptr_t_list\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<range_span32\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<IndexedFastHash\>', -1)

autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<record_id_t_list\>', -1)

autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_SIZE\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_NULL\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_IS_NULL\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_AS\>', -1)

autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<HASHED_SIZED_PTR\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<HASHED_SIZED_PTR_SIZE\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<HASHED_SIZED_PTR_HASH_KEY\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<HASHED_SIZED_PTR_HASH_DATA\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<HASHED_SIZED_PTR_AS\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<HASHED_SIZED_PTR_NULL\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<HASHED_SIZED_PTR_IS_NULL\>', -1)

autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<TABLE_RECORD_FIELD_VALUE\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<TABLE_RECORD_FIELD_VALUE_AS\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<TABLE_RECORD_FIELD_VALUE_AS_SIZED_PTR\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<TABLE_RECORD_FIELD_VALUE_SIZE\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<TABLE_RECORD_FIELD_HASH_DATA\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<TABLE_RECORD_FIELD_HASH_KEY\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<TABLE_RECORD_FIELD_NULL\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<TABLE_RECORD_FIELD_IS_NULL\>', -1)

autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<HASHED_SIZED_PTR_LIST_ITEM_AS\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<HASHED_SIZED_PTR_LIST_ITEM\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<HASHED_SIZED_PTR_LIST\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<HASHED_SIZED_PTR_LIST_SIZE\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<HASHED_SIZED_PTR_LIST_ITEM_HASH_KEY\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<HASHED_SIZED_PTR_LIST_ITEM_HASH_DATA\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<HASHED_SIZED_PTR_LIST_ITEM_SIZE\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<HASHED_SIZED_PTR_LIST_ITEM_PTR\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<HASHED_SIZED_PTR_LIST_NULL\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<HASHED_SIZED_PTR_LIST_IS_NULL\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<HASHED_SIZED_PTR_AS_SIZED_PTR\>', -1)

autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_LIST_ITEM_AS\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_LIST_ITEM\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_LIST_ITEM_PTR\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_LIST_ALL\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_LIST_IS_NULL\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_LIST_ITEM_SIZE\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_LIST_SIZE\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_LIST_NULL\>', -1)

autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_LISTS_LIST_ITEM_AS\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_LISTS_LIST_ITEM\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_LISTS_LIST\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_LISTS_ALL\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_LISTS_LIST_ALL\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_LISTS_LIST_ITEM_SIZE\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_LISTS_SIZE\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_LISTS_LIST_SIZE\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_LISTS_NULL\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_LISTS_IS_NULL\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_LISTS_LIST_IS_NULL\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<SIZED_PTR_LISTS_LIST_ITEM_IS_NULL\>', -1)

autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<RECORD_ID_LIST_SIZE\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<RECORD_ID_LIST_NULL\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<RECORD_ID_LIST_IS_NULL\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<RECORD_ID_LIST_ITEM\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<RECORD_ID_LIST_ALL\>', -1)

autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<U64_LIST_SIZE\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<U64_LIST_ITEM\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<U64_LIST_ALL\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<U64_LIST_NULL\>', -1)
autocmd VimEnter,WinEnter * call matchadd('EagleTypeOps', '\<U64_LIST_IS_NULL\>', -1)

autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleFilter\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleFilter_Group_Member\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleFilter_Comparison\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleFilter_Group\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleFilter_Merge_Type\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleFilter_Type\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleFilter_Comparison_Operation_Type\>', -1)

autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleQueryComponent\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleQueryComponent_List\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleQueryComponent_Field\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleQueryComponent_Constant\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleQueryComponent_Constant_Hashed\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleQueryComponent_ConstantList\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleQueryComponent_Field_AggregateType\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleQueryComponent_Field_Hashed\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleQueryComponent_Field_Hashed_List\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleQueryComponent_Calculation\>', -1)

autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleSchema_Field_Map\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleSchema_Field_Map_Item\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleSchema_Field_Collection\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleSchema_Field_Collection_Item\>', -1)

autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleSortBy_Field\>', -1)
autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleSortBy_Field_List\>', -1)

autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleLimit_Info\>', -1)

autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<PRNCompiledExpression\>', -1)

autocmd VimEnter,WinEnter * call matchadd('StructTypes', '\<EagleSearchResult\>', -1)

autocmd VimEnter,WinEnter * call matchadd('MemoryOps', '\<je_malloc\>', -1)
autocmd VimEnter,WinEnter * call matchadd('MemoryOps', '\<je_calloc\>', -1)
autocmd VimEnter,WinEnter * call matchadd('MemoryOps', '\<je_realloc\>', -1)
autocmd VimEnter,WinEnter * call matchadd('MemoryOps', '\<je_free\>', -1)

autocmd VimEnter,WinEnter * call matchadd('MemoryOps', '\<EagleDynamicBuffer\>', -1)

autocmd VimEnter,WinEnter * call matchadd('DataFunctions', '\<sized_ptr_t_create\>', -1)
autocmd VimEnter,WinEnter * call matchadd('DataFunctions', '\<sized_ptr_t_list_alloc\>', -1)
autocmd VimEnter,WinEnter * call matchadd('DataFunctions', '\<sized_ptr_t_lists_alloc\>', -1)
autocmd VimEnter,WinEnter * call matchadd('DataFunctions', '\<uint64_t_list_alloc\>', -1)
autocmd VimEnter,WinEnter * call matchadd('DataFunctions', '\<uint64_t_list_create\>', -1)
autocmd VimEnter,WinEnter * call matchadd('DataFunctions', '\<uint64_t_list_free\>', -1)
autocmd VimEnter,WinEnter * call matchadd('DataFunctions', '\<record_id_t_list_alloc\>', -1)
autocmd VimEnter,WinEnter * call matchadd('DataFunctions', '\<record_id_t_list_free\>', -1)
autocmd VimEnter,WinEnter * call matchadd('DataFunctions', '\<record_id_t_list_create\>', -1)
autocmd VimEnter,WinEnter * call matchadd('DataFunctions', '\<hashed_sized_ptr_t_list_alloc\>', -1)
autocmd VimEnter,WinEnter * call matchadd('DataFunctions', '\<hashed_sized_ptr_t_list_realloc\>', -1)

